#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ota_pack.py — ESP32-P4 OTA 升级包生成与编译产物收集工具

支持两种用法：
1) 自动模式（由 Demo/CMakeLists.txt 在每次编译完成后自动调用，无需人工执行）：
   python Tools/ota_pack.py --bin Demo/build/Demo.bin --collect-dir Demo/debug --clean
   效果：把 Demo.bin、Demo.elf、bootloader.bin、partition-table.bin、ota_data_initial.bin 复制到
   Demo/debug/，并在 Demo/debug/ESP32P4-VPN/（以及 Demo/debug/ 根目录）生成最新 _crc.bin 与标准 JSON info.txt，
   自动清理旧版本 _crc.bin。

2) 手动模式：
   python Tools/ota_pack.py [--soft x.y.z] [--host <ip>] [--port <port>] [--serve]

格式说明（已对照线上 http://47.104.98.214:8989/ 实测核对）：
- _crc.bin：与单片机完全一致，每 1024 字节数据（末尾 0x00 补齐）+ 2 字节大端 CRC16-MODBUS（0xFFFF/0xA001），共 1026B/块；
  文件名为 <HARD_NO_STR>-<SOFT_NO_STR>_crc.bin。
- info.txt：标准 JSON {"version":"<HARD>-<SOFT>","url":"http://<host>:<port>/<HARD>/<HARD>-<SOFT>_crc.bin"}。
- 服务器目录名必须是固件编译宏 HARD_NO_STR（默认 ESP32P4-VPN）。
"""

import argparse
import http.server
import json
import os
import re
import socketserver
from pathlib import Path

CHUNK_DATA_SIZE = 1024
CHUNK_FULL_SIZE = 1026  # 1024 数据 + 2 字节大端 CRC

# 自动收集到 debug/ 的编译产物（相对 build 目录的路径 -> 在 debug/ 下的文件名）
COLLECT_FILES = [
    (Path("bootloader") / "bootloader.bin", "bootloader.bin"),
    (Path("partition_table") / "partition-table.bin", "partition-table.bin"),
    (Path("ota_data_initial.bin"), "ota_data_initial.bin"),
    (Path("Demo.elf"), "Demo.elf"),
]


def crc16_modbus(data: bytes) -> int:
    """计算 CRC16-MODBUS（初值 0xFFFF，反射多项式 0xA001，无最终异或）。"""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def read_version_macros(main_h: Path):
    """从 main.h 读取 HARD_NO_STR 与 SOFT_NO_STR 宏字符串。"""
    hard = "ESP32P4-VPN"
    soft = "1.1.0.20261226"
    if main_h.is_file():
        text = main_h.read_text(encoding="utf-8", errors="ignore")
        m_h = re.search(r'#define\s+HARD_NO_STR\s+"([^"]+)"', text)
        m_s = re.search(r'#define\s+SOFT_NO_STR\s+"([^"]+)"', text)
        if m_h:
            hard = m_h.group(1)
        if m_s:
            soft = m_s.group(1)
    return hard, soft


def write_if_changed(path: Path, data: bytes):
    """仅在内容变化时写文件，避免无意义的文件时间戳更新。"""
    if path.is_file():
        try:
            if path.read_bytes() == data:
                return
        except OSError:
            pass
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def copy_if_changed(src: Path, dst: Path):
    """源文件存在且内容有变化时才复制到目标位置。"""
    if not src.is_file():
        return False
    data = src.read_bytes()
    write_if_changed(dst, data)
    return True


def make_crc_bin(raw: bytes) -> tuple[bytes, int]:
    """把原始 Demo.bin 转为单片机同款 _crc.bin 字节流。"""
    crc_buf = bytearray()
    nblocks = 0
    for off in range(0, len(raw), CHUNK_DATA_SIZE):
        chunk = raw[off:off + CHUNK_DATA_SIZE]
        if len(chunk) < CHUNK_DATA_SIZE:
            chunk = chunk + b"\x00" * (CHUNK_DATA_SIZE - len(chunk))
        c = crc16_modbus(chunk)
        crc_buf += chunk
        crc_buf.append((c >> 8) & 0xFF)
        crc_buf.append(c & 0xFF)
        nblocks += 1
    return bytes(crc_buf), nblocks


def build_package(bin_path: Path, out_dir: Path, hard: str, soft: str,
                  host: str, port: int, version: str = "", clean: bool = False,
                  also_root: bool = False):
    """生成 <out>/<hard>/<hard>-<soft>_crc.bin 与标准 JSON info.txt；also_root 时在 out_dir 根也放一份。"""
    raw = bin_path.read_bytes()
    if not raw or raw[0] != 0xE9:
        raise ValueError(f"{bin_path} 不是有效的 ESP32 应用镜像（首字节应为 0xE9，当前为 {raw[:1].hex() or 'empty'}）")

    full_ver = version if version else f"{hard}-{soft}"
    file_soft = full_ver[len(hard) + 1:] if full_ver.startswith(hard + "-") else soft
    crc_name = f"{hard}-{file_soft}_crc.bin"
    url = f"http://{host}:{port}/{hard}/{crc_name}"

    hard_dir = out_dir / hard
    hard_dir.mkdir(parents=True, exist_ok=True)

    if clean:
        # 清理旧的 _crc.bin（仅匹配本工具命名 *_crc.bin），保证目录里只有本次编译的最新包，防止误传旧版本
        for folder in ([hard_dir, out_dir] if also_root else [hard_dir]):
            for old in folder.glob("*_crc.bin"):
                if old.is_file():
                    old.unlink()

    crc_data, nblocks = make_crc_bin(raw)
    info_bytes = (json.dumps({"version": full_ver, "url": url}, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")

    write_if_changed(hard_dir / crc_name, crc_data)
    write_if_changed(hard_dir / "info.txt", info_bytes)
    if also_root:
        write_if_changed(out_dir / crc_name, crc_data)
        write_if_changed(out_dir / "info.txt", info_bytes)

    print(f"[ota_pack] 源固件: {bin_path.name} ({len(raw)} B / 0x{len(raw):X}) -> {crc_name} ({nblocks} 块, {len(crc_data)} B)")
    print(f"[ota_pack] info.txt: {info_bytes.decode('utf-8').strip()}")
    print(f"[ota_pack] 服务器上传目录: {hard_dir} （将其中 {crc_name} 与 info.txt 传到服务器 /{hard}/ 下）")


def collect_artifacts(bin_path: Path, collect_dir: Path):
    """把编译产物复制到 debug 目录。"""
    collect_dir.mkdir(parents=True, exist_ok=True)
    build_dir = bin_path.parent
    copied = []
    if copy_if_changed(bin_path, collect_dir / bin_path.name):
        copied.append(bin_path.name)
    for rel, dst_name in COLLECT_FILES:
        if copy_if_changed(build_dir / rel, collect_dir / dst_name):
            copied.append(dst_name)
    print(f"[ota_pack] 编译产物已归集到 {collect_dir.resolve()}: {', '.join(copied)}")


class RangeRequestHandler(http.server.SimpleHTTPRequestHandler):
    """支持单段 HTTP Range (bytes=start-end) 的静态文件 Handler（Python 自带 SimpleHTTPRequestHandler 不支持 206）。"""

    protocol_version = "HTTP/1.0"

    def __init__(self, *args, directory=None, **kwargs):
        super().__init__(*args, directory=directory, **kwargs)

    def _resolve(self):
        path = self.translate_path(self.path)
        if os.path.isdir(path):
            path = os.path.join(path, "index.html")
        if not os.path.isfile(path):
            return None
        return path

    def _send_file(self, head_only: bool):
        path = self._resolve()
        if path is None:
            self.send_error(404, "File not found")
            return
        size = os.path.getsize(path)
        rng = self.headers.get("Range")
        start, end = 0, size - 1
        status = 200

        if rng:
            m = re.fullmatch(r"bytes=(\d*)-(\d*)", rng.strip())
            if not m:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Connection", "close")
                self.end_headers()
                return
            s_str, e_str = m.group(1), m.group(2)
            if s_str == "" and e_str != "":
                n = int(e_str)
                start = max(0, size - n)
            else:
                start = int(s_str) if s_str else 0
                end = int(e_str) if e_str else size - 1
            if start >= size or start > end:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Connection", "close")
                self.end_headers()
                return
            end = min(end, size - 1)
            status = 206

        length = end - start + 1
        self.send_response(status)
        ctype = self.guess_type(path)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(length))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Connection", "close")
        if status == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.end_headers()

        if head_only:
            return
        with open(path, "rb") as f:
            f.seek(start)
            left = length
            while left > 0:
                chunk = f.read(min(left, 65536))
                if not chunk:
                    break
                self.wfile.write(chunk)
                left -= len(chunk)

    def do_GET(self):
        self._send_file(head_only=False)

    def do_HEAD(self):
        self._send_file(head_only=True)


class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve_dir(root: Path, bind: str, port: int):
    handler = lambda *args, **kw: RangeRequestHandler(*args, directory=str(root), **kw)  # noqa: E731
    httpd = ThreadedHTTPServer((bind, port), handler)
    print(f"[ota_serve] serving {root.resolve()} at http://{bind}:{port}/ (Ctrl+C to stop, Range/HEAD supported)", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n[ota_serve] stopped")


def main():
    here = Path(__file__).resolve().parent
    proj_root = here.parent
    default_bin = proj_root / "Demo" / "build" / "Demo.bin"
    default_main_h = proj_root / "Demo" / "main" / "main.h"

    ap = argparse.ArgumentParser(description="ESP32-P4 OTA 升级包生成与编译产物自动收集工具")
    ap.add_argument("--bin", default=str(default_bin), help="原始固件 Demo.bin 路径（默认 Demo/build/Demo.bin）")
    ap.add_argument("--out", default=str(proj_root / "Demo" / "build" / "ota_pkg"),
                    help="手动模式输出根目录（默认 Demo/build/ota_pkg，其下生成 <HARD>/ 文件夹）")
    ap.add_argument("--collect-dir", default="",
                    help="自动收集模式：把编译产物与 OTA 包都输出到该目录（如 Demo/debug），并在根目录也放一份 _crc.bin 和 info.txt")
    ap.add_argument("--clean", action="store_true", help="生成前清理输出目录中旧的 *_crc.bin（自动模式默认开启）")
    ap.add_argument("--hard", default="", help="硬件型号目录名（默认取 main.h 的 HARD_NO_STR）")
    ap.add_argument("--soft", default="", help="软件版本号段（默认取 main.h 的 SOFT_NO_STR）")
    ap.add_argument("--version", default="", help="info.txt 完整 version 字符串（默认 <HARD>-<SOFT>）")
    ap.add_argument("--host", default="47.104.98.214", help="写入 info.txt url 的主机地址（默认正式服务器 47.104.98.214）")
    ap.add_argument("--port", type=int, default=8989, help="写入 info.txt url 的端口（默认正式服务器 8989；--serve 时也作监听端口）")
    ap.add_argument("--serve", action="store_true", help="启动本地支持 Range/HEAD 的 HTTP 测试服务器")
    ap.add_argument("--root", default="", help="--serve 时托管的目录（默认取 --out 或 --collect-dir）")
    ap.add_argument("--no-pack", action="store_true", help="跳过打包，只启动服务器托管目录（需配合 --serve）")
    args = ap.parse_args()

    default_hard, default_soft = read_version_macros(default_main_h)
    hard = args.hard or default_hard
    soft = args.soft or default_soft

    if not args.no_pack:
        bin_path = Path(args.bin)
        if args.collect_dir:
            collect_dir = Path(args.collect_dir)
            collect_artifacts(bin_path, collect_dir)
            build_package(bin_path, collect_dir, hard, soft, args.host, args.port, args.version,
                          clean=True, also_root=True)
        else:
            build_package(bin_path, Path(args.out), hard, soft, args.host, args.port, args.version,
                          clean=args.clean, also_root=False)

    if args.serve:
        default_root = Path(args.collect_dir) if args.collect_dir else Path(args.out)
        root = Path(args.root) if args.root else default_root
        if not root.is_dir():
            raise SystemExit(f"serve root not found: {root}")
        serve_dir(root, "0.0.0.0", args.port)


if __name__ == "__main__":
    main()
