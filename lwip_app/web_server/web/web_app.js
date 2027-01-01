/*
 * web_app.js - ESP32-P4 智能网关 Web 前端
 * 架构：esp_http_server + REST JSON (/api/mcu/page, /api/mcu/cmd) + EMBED_FILES 内嵌资源
 * 界面参数：21 个业务页签（238 参数 / 28 按钮）由单片机参考 index.shtml 的 model[1..21] 原样驱动，
 *           另增“4G 流程”只读页签（扩展“切换插卡SIM1 / 切换贴片卡SIM2”按钮，共 30 按钮），
 *           实时展示 esp_modem AT 初始化 18 步与最近 32 条 AT 指令日志
 * 本地预览：直接双击 web_index.html（file:// 协议）时自动进入预览模式，使用模拟数据渲染全部页面
 */
'use strict';

var MCU_PAGES = [{"label":"系统参数","btntype":"systemStatus","nodes":[["硬件型号","","no3"],["软件版本号","","no2"],["终端序列号","","no1"]],"btns":[]},{"label":"电量","btntype":"VACollection","nodes":[["总电压(V)","","vol"],["总电流(mA)","","cur"],["总功率(W)","","power"],["总用电量(Wh)","","elec"],["通道1电压(V)","","vol1"],["通道1电流(mA)","","cur1"],["通道1功率(W)","","power1"],["通道1用电量(Wh)","","elec1"],["通道2电压(V)","","vol2"],["通道2电流(mA)","","cur2"],["通道2功率(W)","","power2"],["通道2用电量(Wh)","","elec2"],["通道3电压(V)","","vol3"],["通道3电流(mA)","","cur3"],["通道3功率(W)","","power3"],["通道3用电量(Wh)","","elec3"],["通道4电压(V)","","vol4"],["通道4电流(mA)","","cur4"],["通道4功率(W)","","power4"],["通道4用电量(Wh)","","elec4"],["通道5电压(V)","","vol5"],["通道5电流(mA)","","cur5"],["通道5功率(W)","","power5"],["通道5用电量(Wh)","","elec5"],["通道6电压(V)","","vol6"],["通道6电流(mA)","","cur6"],["通道6功率(W)","","power6"],["通道6用电量(Wh)","","elec6"],["通道7电压(V)","","vol7"],["通道7电流(mA)","","cur7"],["通道7功率(W)","","power7"],["通道7用电量(Wh)","","elec7"],["通道8电压(V)","","vol8"],["通道8电流(mA)","","cur8"],["通道8功率(W)","","power8"],["通道8用电量(Wh)","","elec8"]],"btns":[]},{"label":"开关状态","btntype":"switchStatus","nodes":[["继电器1","","sw1",{"type":"switch"}],["继电器2","","sw2",{"type":"switch"}],["继电器3","","sw3",{"type":"switch"}],["继电器4","","sw4",{"type":"switch"}],["继电器5","","sw5",{"type":"switch"}],["继电器6","","sw6",{"type":"switch"}],["继电器7","","sw7",{"type":"switch"}],["继电器8","","sw8",{"type":"switch"}]],"btns":[]},{"label":"传感器","btntype":"sensorCollection","nodes":[["温度","","temp"],["湿度","","humi"],["箱体姿态","","pose"],["箱门状态","","door"],["防雷器状态","","spd"],["水浸状态","","water"],["漏电","","ld"],["直流电压(V)","","dcin"],["电磁锁","","elock"]],"btns":[]},{"label":"控制器参数","btntype":"controllerData","nodes":[["通信状态","","m_comm"],["数据更新","","m_upd"],["蓄电池电量(%)","","m_soc"],["蓄电池电压(V)","","m_bv"],["蓄电池电流(A)","","m_ba"],["蓄电池功率(W)","","m_bp"],["负载电压(V)","","m_lv"],["负载电流(A)","","m_la"],["负载功率(W)","","m_lp"],["太阳能电压(V)","","m_sv"],["太阳能电流(A)","","m_sa"],["发电功率(W)","","m_sp"],["当日充电量(kWh)","","m_dc"],["累计充电量(kWh)","","m_tc"],["当日用电量(kWh)","","m_dd"],["累计用电量(kWh)","","m_td"],["环境温度(℃)","","m_at"],["机内温度(℃)","","m_dt"],["运行天数","","m_rd"],["昼夜状态","","m_dn"],["充电状态","","m_cs"],["蓄电池状态","","m_bs"],["高温保护","","m_ht"],["过放次数","","m_od"],["充满次数","","m_fc"]],"btns":[]},{"label":"阈值设置","btntype":"ThresholdData","nodes":[["高压(V)","","aa"],["低压(V)","","ab"],["电流(mA)","","ac"],["姿态角度(°)","","ad"],["温度_高","","ae"],["温度_低","","af"],["湿度_高","","ag"],["湿度_低","","ah"],["箱门时间","","ak"],["漏电(mA)","","am"],["重启次数","","bc"],["重启时间","","bd"],["网络延时时间","","N"],["直流高压(V)","","bi"],["直流低压(V)","","bj"],["直流断电(V)","","bk"]],"btns":[["保存","threshold_save"]]},{"label":"北斗定位","btntype":"BeidouData","nodes":[["卫星数量","","bd_num"],["信号强度","","bd_signal"],["定位状态","","bd_status"],["经度","","bd_lon"],["纬度","","bd_lat"],["方向","","bd_dir"]],"btns":[]},{"label":"系统配置","btntype":"systemSetting","nodes":[["同步时间","","a"],["本机ID","","b"],["设备名称","","c"],["登陆密码","","d"],["网络连接状态","","C"],["传输方式","","tran",{"type":"select","options":["有线传输","无线传输","自动切换"]}],["上报间隔时间","","J"]],"btns":[["保存","set_save"]]},{"label":"无线网络","btntype":"gprsSetting","nodes":[["信息强度","","sign"],["模块状态","","gprs"],["通信模式","","mode"],["USB连接","","usb_link"],["ECM IP","","ecm_ip"],["ECM网关","","ecm_gw"],["ECM MAC","","ecm_mac"],["USB速率","","usb_speed"],["平台连接","","server"],["平台地址","","server_addr"],["SIM卡ICCID","","iccid"],["模块型号","","model"],["模块IMEI","","imei"]],"btns":[]},{"label":"4G 流程","btntype":"modemFlow","nodes":[],"btns":[["刷新流程","modem_refresh"],["复位4G模组","modem_reset"],["网络重拨","modem_redial"],["切换插卡SIM1","modem_sim1"],["切换贴片卡SIM2","modem_sim2"]]},{"label":"有线网络","btntype":"networkSetting","nodes":[["IP","","e"],["子网掩码","","f"],["网关","","g"],["DNS","","h"],["MAC","","L"],["主网地址1","","i"],["主网地址2","","K"],["组播IP","","O"],["组播端口","","P"],["交换机IP","","bf"]],"btns":[["保存","local_save"]]},{"label":"摄像头参数","btntype":"caremaSetting","nodes":[["摄像机1","","m"],["品牌","","a_b",{"type":"select","options":["海康","大华","其他"]}],["摄像机2","","n"],["品牌","","b_b",{"type":"select","options":["海康","大华","其他"]}],["摄像机3","","o"],["品牌","","c_b",{"type":"select","options":["海康","大华","其他"]}],["摄像机4","","p"],["品牌","","d_b",{"type":"select","options":["海康","大华","其他"]}],["摄像机5","","q"],["品牌","","e_b",{"type":"select","options":["海康","大华","其他"]}],["摄像机6","","r"],["品牌","","f_b",{"type":"select","options":["海康","大华","其他"]}],["检测方式","","camera_tran",{"type":"select","options":["PING方式","端口扫描","RTSP拉流测试"]}]],"btns":[["保存","camera_save"]]},{"label":"摄像机账号","btntype":"carema_user","nodes":[["摄像机1账号","","a1"],["摄像机1密码","","b1"],["摄像机1端口","","c1"],["摄像机2账号","","a2"],["摄像机2密码","","b2"],["摄像机2端口","","c2"],["摄像机3账号","","a3"],["摄像机3密码","","b3"],["摄像机3端口","","c3"],["摄像机4账号","","a4"],["摄像机4密码","","b4"],["摄像机4端口","","c4"],["摄像机5账号","","a5"],["摄像机5密码","","b5"],["摄像机5端口","","c5"],["摄像机6账号","","a6"],["摄像机6密码","","b6"],["摄像机6端口","","c6"]],"btns":[["保存","caremapwd_save"]]},{"label":"4G隧道","btntype":"tunnelSetting","nodes":[["隧道使能","","tun_en",{"type":"select","options":["关闭","开启"]}],["隧道服务器地址","","tun_host"],["隧道服务器端口","","tun_port"],["隧道令牌token","","tun_token"],["转发目标","","tun_target",{"type":"select","options":["本机web","摄像机1","摄像机2","摄像机3","摄像机4","摄像机5","摄像机6"]}],["隧道状态","","tun_state",null,1],["当前并发路数","","tun_streams",null,1],["累计转发字节","","tun_bytes",null,1]],"btns":[["保存","tunnel_save"],["刷新状态","tunnel_refresh"]]},{"label":"拍照测试","btntype":"cameraPhoto","nodes":[["拍照状态","","photo_state",null,1],["图片大小(byte)","","photo_size",null,1],["最新文件","","photo_path",null,1],["图片上传状态","","upload_state",null,1]],"btns":[["拍照","photo_take"],["刷新状态","photo_refresh"]]},{"label":"加密配置","btntype":"cryptoSetting","nodes":[["加密使能","","crypto_en",{"type":"select","options":["关闭","开启"]}],["加密算法","","crypto_alg",{"type":"select","options":["关闭","SM4(芯片)"]}],["加密模式","","crypto_mode",{"type":"select","options":["ECB","CBC"]}],["SM4密钥(32位hex)","","crypto_key"],["CBC初始向量(32位hex)","","crypto_iv"],["加密芯片状态","","crypto_chip",null,1],["当前算法","","crypto_cur",null,1]],"btns":[["保存","crypto_save"],["刷新状态","crypto_refresh"]]},{"label":"平台配置","btntype":"serverset","nodes":[["内网1地址","","D"],["内网1端口","","E"],["外网1地址","","F"],["外网1端口","","G"],["内网1地址_备份","","ae"],["内网1端口_备份","","af"],["外网1地址_备份","","ag"],["外网1端口_备份","","ah"]],"btns":[["保存","remote_save"]]},{"label":"服务器","btntype":"update_addr","nodes":[["升级url","","ba"],["升级端口","","bb"],["上传url","","bg"],["上传端口","","bh"]],"btns":[["保存","update_save"]]},{"label":"SD存储","btntype":"sdStorage","nodes":[["卡状态","","sd_cd"],["挂载状态","","sd_mnt"],["卡类型","","sd_type"],["卡容量","","sd_cap"],["RCA","","sd_rca"],["CID","","sd_cid"],["文件系统","","sd_fs"],["簇大小","","sd_clu"],["总空间","","sd_total"],["已用空间","","sd_used"],["剩余空间","","sd_free"],["根目录项","","sd_items"],["检测引脚","","sd_pin"]],"btns":[]},{"label":"SNMP配置","btntype":"snmp_set","nodes":[["海康-品牌","","s0_0"],["海康-型号","","s0_1"],["海康-序列号","","s0_2"],["海康-CPU","","s0_3"],["海康-内存","","s0_4"],["海康-码流","","s0_5"],["海康-MAC","","s0_6"],["大华-品牌","","s1_0"],["大华-型号","","s1_1"],["大华-序列号","","s1_2"],["大华-CPU","","s1_3"],["大华-内存","","s1_4"],["大华-码流","","s1_5"],["大华-MAC","","s1_6"],["宇视-品牌","","s2_0"],["宇视-型号","","s2_1"],["宇视-序列号","","s2_2"],["宇视-CPU","","s2_3"],["宇视-内存","","s2_4"],["宇视-码流","","s2_5"],["宇视-MAC","","s2_6"],["光猫-品牌","","s3_0"],["光猫-型号","","s3_1"],["光猫-光功率","","s3_2"],["光猫-端口","","s3_3"],["交换机-品牌","","s4_0"],["交换机-型号","","s4_1"],["交换机-端口","","s4_2"],["交换机-POE","","s4_3"],["交换机-POE功率","","s4_4"]],"btns":[["保存","snmp_save"]]},{"label":"SNMP测试","btntype":"snmp_test","nodes":[["设备类型","","dev_type",{"type":"select","options":["IPC1","IPC2","IPC3","IPC4","IPC5","IPC6","光猫","交换机"]}]],"btns":[["发送","snmp_send"]]},{"label":"系统操作","btntype":"system","nodes":[],"btns":[["系统升级-有线","updatelwip"],["系统升级-无线","updategprs"],["恢复出厂","reset"],["设备重启","reboot"],["擦除存储","eacres"],["摄像机搜索","carema"],["SNMP查摄像机1","snmpcamera1"],["打印日志内容","printlog"],["打印日志文件信息","printloginfo"],["打印mib","printmib"],["清除当前批次","clearcurrent"],["文件上传","uploadfile"],["开锁测试","elock_unlock"]]}];

var IS_FILE_PREVIEW = (window.location.protocol === 'file:');
var g_preview_mode = IS_FILE_PREVIEW;
var TOKEN_KEY = 'esp32p4_web_token';
var g_token = '';
var g_force_pwd_mode = false;       /* 默认密码首次登录强制改密中：禁止关闭登录弹窗 */
var g_force_old_pwd = '';           /* 本次登录输入的原密码（仅在内存中暂存用于后端核对） */
var g_current_bt = MCU_PAGES[0].btntype;

/* 与参考例程一致的正则：/^(?=.*[a-z])(?=.*[A-Z])(?=.*\d)[\s\S]{8,12}$/ */
function passwordStrengthOk(pwd) {
    return /^(?=.*[a-z])(?=.*[A-Z])(?=.*\d)[\s\S]{8,12}$/.test(pwd || '');
}
var PWD_FORMAT_MSG = '请输入正确的密码格式：\n密码长度:8-12\n密码由数字+大写英文字母+小写英文字母组成';
var g_page_cache = {};
var g_loading_page = {};
var g_busy_cmd = false;
var g_top_poll_busy = false;
var g_page_poll_busy = false;
var g_onvif_timer = null;

/* 纯只读监控页（字段全部只读、无参数保存语义、2 秒整体刷新） */
var RO_PAGES = {
    systemStatus: true,
    VACollection: true,
    sensorCollection: true,
    controllerData: true,
    BeidouData: true,
    gprsSetting: true,
    modemFlow: true,
    sdStorage: true
};

/* 可编辑页中额外标记为只读的字段（与单片机参考语义一致） */
var RO_FIELDS = {
    systemSetting: { C: true },
    serverset: { ae: true, af: true, ag: true, ah: true },
    tunnelSetting: { tun_target: true }
};

/* 每 2 秒自动轮询的页面配置：all=整页刷新；keys=只刷指定字段；extra=只刷附加状态卡 */
var POLL_PAGES = {
    systemStatus: { all: true },
    VACollection: { all: true },
    switchStatus: { all: true },
    sensorCollection: { all: true },
    BeidouData: { all: true },
    gprsSetting: { all: true },
    modemFlow: { all: true },
    sdStorage: { all: true },
    cameraPhoto: { all: true },
    systemSetting: { keys: ['C'] },
    tunnelSetting: { keys: ['tun_target', 'tun_state', 'tun_streams', 'tun_bytes'] },
    snmp_test: { extra: true },
    system: { extra: true }
};

/* 字段分组（仅决定卡片排版，任何未列入分组的字段会自动放入“参数”兜底卡片，保证零遗漏） */
var GROUPS = {
    ThresholdData: [
        { title: '交流电压 / 电流阈值', keys: ['aa', 'ab', 'ac'] },
        { title: '温度 / 湿度阈值', keys: ['ae', 'af', 'ag', 'ah'] },
        { title: '姿态 / 漏电阈值', keys: ['ad', 'am'] },
        { title: '箱门 / 重启 / 网络延时', keys: ['ak', 'bc', 'bd', 'N'] },
        { title: '直流电压阈值', keys: ['bi', 'bj', 'bk'] }
    ],
    systemSetting: [
        { title: '设备标识与登录安全', keys: ['b', 'c', 'd', 'C'] },
        { title: '时间与数据传输', keys: ['a', 'tran', 'J'] }
    ],
    tunnelSetting: [
        { title: '隧道参数（修改后点击“保存”生效）', keys: ['tun_en', 'tun_host', 'tun_port', 'tun_token'] },
        { title: '转发目标与运行状态（只读，转发目标随 PC 助手所选通道自动同步）', keys: ['tun_target', 'tun_state', 'tun_streams', 'tun_bytes'] }
    ],
    cryptoSetting: [
        { title: 'SM4 加密参数配置', keys: ['crypto_en', 'crypto_alg', 'crypto_mode', 'crypto_key', 'crypto_iv'] },
        { title: '芯片运行状态（只读）', keys: ['crypto_chip', 'crypto_cur'] }
    ],
    serverset: [
        { title: '主平台服务器（可编辑保存）', keys: ['D', 'E', 'F', 'G'] },
        { title: '备份平台参数（只读，与单片机版一致）', keys: ['ae', 'af', 'ag', 'ah'] }
    ],
    caremaSetting: [
        { title: '摄像机 1~3（IP 与品牌）', keys: ['m', 'a_b', 'n', 'b_b', 'o', 'c_b'] },
        { title: '摄像机 4~6（IP 与品牌）', keys: ['p', 'd_b', 'q', 'e_b', 'r', 'f_b'] },
        { title: '摄像机检测方式', keys: ['camera_tran'] }
    ],
    snmp_set: [
        { title: 'IPC 海康 OID 配置', keys: ['s0_0', 's0_1', 's0_2', 's0_3', 's0_4', 's0_5', 's0_6'] },
        { title: 'IPC 大华 OID 配置', keys: ['s1_0', 's1_1', 's1_2', 's1_3', 's1_4', 's1_5', 's1_6'] },
        { title: 'IPC 宇视 OID 配置', keys: ['s2_0', 's2_1', 's2_2', 's2_3', 's2_4', 's2_5', 's2_6'] },
        { title: '光猫 OID 配置', keys: ['s3_0', 's3_1', 's3_2', 's3_3'] },
        { title: '交换机 OID 配置', keys: ['s4_0', 's4_1', 's4_2', 's4_3', 's4_4'] }
    ]
};

/* 分组以多列网格展示卡片页的容器类名 */
var GRID2_GROUP_PAGES = { carema_user: true, snmp_set: true, ThresholdData: true };

var FIELD_HINTS = {
    systemSetting: {
        a: '支持 YYYY-MM-DD HH:MM:SS 或 YYYY/MM/DD HH:MM:SS，修改后随“保存”生效',
        b: '十六进制格式（如 1A2B）',
        d: '显示 ****** 表示保持原密码；输入新密码须为 8~12 位含大小写字母和数字'
    },
    ThresholdData: { ak: '格式 HH:MM-HH:MM，例如 07:00-19:00' },
    tunnelSetting: { tun_target: '只读：随 PC 预览助手所选通道自动同步（页面每 2 秒自动刷新），无需在此设置' }
};

/* 提交整页参数的动作指令 */
var SAVE_CMDS = {
    threshold_save: true, set_save: true, local_save: true, camera_save: true,
    caremapwd_save: true, tunnel_save: true, crypto_save: true, remote_save: true,
    update_save: true, snmp_save: true, snmp_send: true
};
/* 仅本地重新拉取数据的刷新按钮（不向单片机发控制命令） */
var LOCAL_REFRESH_CMDS = { photo_refresh: true, tunnel_refresh: true, crypto_refresh: true, modem_refresh: true };
/* 需要二次确认的危险/维护按钮 */
var CONFIRM_TEXT = {
    reset: '确认恢复出厂设置？设备参数将被恢复为默认值！',
    reboot: '确认重启设备？',
    eacres: '警告：将擦除设备日志存储分区并自动重启设备，确认继续？',
    clearcurrent: '确认清除当前批次的日志？',
    updatelwip: '确认启动“有线网络系统升级”？升级过程中请勿断电或断网。',
    updategprs: '确认启动“4G 无线系统升级”？升级过程中请勿断电。',
    modem_reset: '确认复位 4G 模组？模组将重新开机并依次执行全部 AT 初始化流程。',
    modem_redial: '确认重新激活 PDP 并重连平台 TCP？',
    modem_sim1: '确认切换到外置插卡 SIM1（USIM0）？模组将关闭当前数据连接，重新选卡并注册网络。',
    modem_sim2: '确认切换到贴片卡 SIM2（USIM1）？模组将关闭当前数据连接，重新选卡并注册网络。'
};

function el(id) { return document.getElementById(id); }
function esc(s) {
    return String(s === undefined || s === null ? '' : s)
        .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
        .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}
function findPage(bt) {
    for (var i = 0; i < MCU_PAGES.length; i++) if (MCU_PAGES[i].btntype === bt) return MCU_PAGES[i];
    return null;
}
function getToken() {
    if (g_token) return g_token;
    try { g_token = sessionStorage.getItem(TOKEN_KEY) || ''; } catch (e) { g_token = ''; }
    return g_token;
}
function setToken(t) {
    g_token = t || '';
    try { if (t) sessionStorage.setItem(TOKEN_KEY, t); else sessionStorage.removeItem(TOKEN_KEY); } catch (e) {}
}

function toast(msg, type) {
    var box = el('toast-box');
    if (!box) { alert(msg); return; }
    var d = document.createElement('div');
    d.className = 'toast ' + (type === 'err' ? 'toast-err' : (type === 'info' ? 'toast-info' : 'toast-ok'));
    d.textContent = msg;
    box.appendChild(d);
    setTimeout(function () { if (d.parentNode) d.parentNode.removeChild(d); }, type === 'err' ? 5500 : 3600);
}

/* ------------------------------- REST 请求封装 ------------------------------- */
function apiRequest(method, url, bodyObj) {
    if (g_preview_mode) return Preview.handle(method, url, bodyObj);
    var headers = { 'Accept': 'application/json' };
    var tok = getToken();
    if (tok) headers['Authorization'] = 'Bearer ' + tok;
    if (bodyObj !== undefined && bodyObj !== null) headers['Content-Type'] = 'application/json';
    return fetch(url, {
        method: method,
        headers: headers,
        body: bodyObj !== undefined && bodyObj !== null ? JSON.stringify(bodyObj) : undefined,
        cache: 'no-store'
    }).then(function (resp) {
        return resp.text().then(function (txt) {
            var data = null;
            try { data = JSON.parse(txt); } catch (e) {}
            if (!data || typeof data !== 'object') data = { ok: false, error: txt || ('HTTP ' + resp.status) };
            if (resp.status === 401) {
                var err = new Error(data.error || '未登录或登录已过期');
                err.status = 401;
                throw err;
            }
            if (resp.status === 403 && data.must_change_password) {
                Auth.enterForceChange('');
            }
            if (!resp.ok || data.ok === false) {
                var e2 = new Error(data.error || data.msg || ('HTTP ' + resp.status));
                e2.status = resp.status;
                throw e2;
            }
            return data;
        });
    });
}

/* ------------------------------- 本地双击预览模拟器 ------------------------------- */
var Preview = {
    mock: {},
    simSlot: 0,                 /* 预览模式当前 SIM 卡槽：0=外置插卡 SIM1，1=贴片卡 SIM2 */
    simLogged: false,
    simDefaultPwd: true,        /* 预览模式默认模拟出厂未改密码状态，首次登录触发强制改密 */
    ensurePage: function (bt) {
        if (!this.mock[bt]) this.mock[bt] = sampleData(bt);
        return this.mock[bt];
    },
    handle: function (method, url, body) {
        var self = this;
        return new Promise(function (resolve, reject) {
            setTimeout(function () {
                if (url === '/api/ota' && method === 'GET') {
                    resolve({ ok: true, mode: 0, state: 0, channel_rndis: false, error_code: 0, written: 0, total: 0, percent: 0, running: false, message: '预览模式模拟数据（未连接设备）', run_part: 'ota_0', boot_part: 'ota_0', next_part: 'ota_1', part_size: 2097152, version: '1.1.0.20261226' });
                    return;
                }
                if ((url === '/api/ota/url' || url === '/api/ota/cancel') && method === 'POST') {
                    resolve({ ok: true });
                    return;
                }
                if (url === '/api/auth/login' && method === 'POST') {
                    self.simLogged = true;
                    resolve({ ok: true, token: 'preview-token', default_password: self.simDefaultPwd, must_change_password: self.simDefaultPwd });
                    return;
                }
                if (url === '/api/auth/logout' && method === 'POST') {
                    self.simLogged = false;
                    resolve({ ok: true });
                    return;
                }
                if (url === '/api/auth/password' && method === 'POST') {
                    body = body || {};
                    if (!passwordStrengthOk(body.new_password)) {
                        reject(new Error('密码格式错误：长度须为8~12位，由数字+大写英文字母+小写英文字母组成'));
                        return;
                    }
                    self.simDefaultPwd = false;
                    resolve({ ok: true, default_password: false, must_change_password: false });
                    return;
                }
                if (url.indexOf('/api/mcu/page?p=') === 0) {
                    var p = decodeURIComponent(url.split('p=')[1].split('&')[0]);
                    var d = {};
                    var src = self.ensurePage(p);
                    for (var k in src) if (Object.prototype.hasOwnProperty.call(src, k)) d[k] = src[k];
                    if (p === 'systemSetting') {
                        var now = new Date();
                        d.a = now.getFullYear() + '/' + pad2(now.getMonth() + 1) + '/' + pad2(now.getDate()) + ' ' + pad2(now.getHours()) + ':' + pad2(now.getMinutes()) + ':' + pad2(now.getSeconds());
                    }
                    if (p === 'switchStatus') {
                        for (var i = 1; i <= 8; i++) d['sw' + i] = self._sw && self._sw[i] ? 1 : 0;
                    }
                    resolve({ ok: true, btntype: p, data: d });
                    return;
                }
                if (url === '/api/mcu/cmd' && method === 'POST') {
                    body = body || {};
                    var cmd = body.cmd;
                    for (var pk in self.mock) {
                        if (!Object.prototype.hasOwnProperty.call(self.mock, pk)) continue;
                        var o = self.mock[pk];
                        for (var bk in body) {
                            if (Object.prototype.hasOwnProperty.call(o, bk) && bk !== 'cmd') {
                                o[bk] = body[bk];
                            }
                        }
                    }
                    var extraMsg = {
                        threshold_save: '阈值参数已模拟保存（预览模式未写入硬件）',
                        set_save: '系统配置已模拟保存',
                        local_save: '有线网络参数已模拟保存',
                        camera_save: '摄像机参数已模拟保存',
                        caremapwd_save: '摄像机账号已模拟保存',
                        tunnel_save: '4G 隧道参数已模拟保存',
                        crypto_save: '加密配置已模拟保存',
                        remote_save: '平台服务器参数已模拟保存',
                        update_save: '升级/上传服务器地址已模拟保存',
                        snmp_save: 'SNMP OID 已模拟保存',
                        snmp_send: 'SNMP 查询已模拟发送（请查看下方结果区）',
                        photo_take: '拍照成功，已保存到 SD 卡（预览模式为模拟图片）',
                        switch: '已触发对应继电器动作（预览模式模拟）',
                        reboot: '设备将在 1 秒后重启（预览模式不执行真实重启）',
                        reset: '已执行恢复出厂参数设置（预览模式）',
                        modem_refresh: '已刷新 4G 流程状态（预览模式）',
                        modem_reset: '已模拟复位 4G 模组并重新执行初始化流程（预览模式）',
                        modem_redial: '已模拟 PDP 重拨与平台重连（预览模式）',
                        modem_sim1: '已模拟切换到外置插卡 SIM1（预览模式）',
                        modem_sim2: '已模拟切换到贴片卡 SIM2（预览模式）'
                    };
                    if (cmd === 'modem_sim1') self.simSlot = 0;
                    if (cmd === 'modem_sim2') self.simSlot = 1;
                    if (cmd === 'switch') {
                        if (!self._sw) self._sw = {};
                        for (var i = 1; i <= 8; i++) {
                            var act = Number(body['sw' + i + '_act']);
                            var v = body['sw' + i + '_switch'];
                            if (act === 1) self._sw[i] = 1;
                            else if (act === 2) self._sw[i] = 0;
                            else if (act === 3) self._sw[i] = self._sw[i] ? 0 : 1;
                            else if (String(v) === '1') self._sw[i] = 1;
                        }
                    }
                    if (cmd === 'reset') {
                        /* 恢复出厂后清空预览缓存，重新按出厂默认参数填充 */
                        self.mock = {};
                    }
                    if (cmd === 'photo_take') {
                        var pd = self.ensurePage('cameraPhoto');
                        pd.photo_state = 'READY（预览模拟）';
                        pd.photo_size = 28672;
                        pd.photo_path = '/sdcard/photo_20261228_120000.jpg';
                    }
                    if (cmd === 'snmp_send') {
                        var sd = self.ensurePage('snmp_test');
                        sd.snmp_state_text = '结束';
                        sd.res_0 = 'Hikvision'; sd.res_1 = 'DS-2CD3T46'; sd.res_2 = 'DS-20261228';
                        sd.res_3 = '12%'; sd.res_4 = '45%'; sd.res_5 = '4096kbps'; sd.res_6 = 'AA:BB:CC:DD:EE:01';
                    }
                    resolve({ ok: true, msg: extraMsg[cmd] || ('[本地预览] 已模拟执行指令：' + cmd + '（未连接真实设备）') });
                    return;
                }
                if (url === '/api/modem/flow' && method === 'GET') {
                    resolve({ ok: true, data: self.modemFlowData() });
                    return;
                }
                if (url === '/api/status') {
                    resolve({
                        ok: true, ver: 'V3.0.0-P4', hw_ver: 'ESP32-P4-V1', time: new Date().toLocaleString(),
                        ip: '192.168.1.30', eth_link: 1, eth_tcp: 2, csq: 26, gsm_tcp: 1, name: ''
                    });
                    return;
                }
                if (url === '/api/cameras' && method === 'GET') {
                    resolve({
                        ok: true, onvif_state: 0, discovered_num: 2,
                        discovered: [
                            { ip: '192.168.1.64', mac: 'AA:BB:CC:00:00:01', brand: 0, model: 'DS-2CD3T46WD', osd: 'CAM1' },
                            { ip: '192.168.1.65', mac: 'AA:BB:CC:00:00:02', brand: 1, model: 'DH-IPC-HFW2433', osd: 'CAM2' }
                        ],
                        cameras: []
                    });
                    return;
                }
                if (url === '/api/cameras/search' && method === 'POST') {
                    resolve({ ok: true });
                    return;
                }
                resolve({ ok: true });
            }, 120);
        });
    },
    /* 本地预览模式下的 4G 流程快照（18 步名称与 gsm_flow.c 保持一致） */
    modemFlowData: function () {
        var slot = this.simSlot ? 1 : 0;
        var names = [
            '开机上电 (BOOT)', 'AT 通信检测 (ATE0)', '选择 SIM 卡槽', 'SIM 卡就绪 (CPIN)',
            '读取 ICCID', '协议栈使能 (CFUN)', '网络注册 (CEREG)', '同步模组时间 (CCLK)',
            '查询 PDP 状态 (CGACT?)', '激活 PDP (CGACT=1,1)', '获取本地 IP (CGPADDR)',
            '查询模块型号 (CGMM)', '查询模块 IMEI (CGSN)', '查询信号强度 (CSQ)',
            '平台 TCP 连接 (RNDIS/Socket)', '平台数据收发 (RNDIS Socket)', '断链与复位处理', '模组初始化完成 (READY)'
        ];
        var details = [
            '模组 UART4 115200 已就绪', 'ATE0 应答 OK', slot === 1 ? 'USIM1 贴片卡已选中' : 'USIM0 外置卡已选中', '+CPIN: READY',
            slot === 1 ? '*ICCID: "898604681523C0037582"' : '*ICCID: "898604681523C0037581"', '+CFUN: 1', '+CEREG: 0,1', '26/12/28,12:00:00+32',
            '+CGACT: 1,0', 'OK', '10.12.34.56', '+CGMM: ML3530',
            '+CGSN: 861234567890123', '+CSQ: 26,99', 'RNDIS DHCP 获得 IP 192.168.10.2', 'socket 链路 0 收发正常',
            '无断链记录', '全部初始化流程完成'
        ];
        var steps = names.map(function (n, i) {
            var st = i === 15 ? 1 : 2;
            return { name: n, state: st, detail: details[i], last_ms: (i + 1) * 120, retries: 0 };
        });
        var cmds = [
            ['ATE0', 'OK', 0], ['AT+CPIN?', '+CPIN: READY', 0], ['AT*ICCID?', '*ICCID: "89860012345678901234"', 0],
            ['AT+CFUN=1', 'OK', 0], ['AT+CEREG?', '+CEREG: 0,1', 0], ['AT+CCLK?', '+CCLK: "26/12/28,12:00:00+32"', 0],
            ['AT+CGACT?', '+CGACT: 1,0', 0], ['AT+CGDCONT=1,"IP","CMIOT"', 'OK', 0],
            ['AT+CGACT=1,1', 'OK', 0], ['AT+CGPADDR=1', '+CGPADDR: 1,10.12.34.56', 0],
            ['AT+CGMM', '+CGMM: ML3530', 0], ['AT+CGSN', '+CGSN: 861234567890123', 0],
            ['AT+CSQ', '+CSQ: 26,99', 0], ['AT+MDIALUP=1,1', 'OK (USB RNDIS 拨号)', 0],
            ['RNDIS + lwIP socket connect/send', 'socket 0 已连接并收发 24 字节', 0]
        ];
        var atLog = cmds.map(function (c, i) {
            return { seq: i + 1, time_ms: (i + 1) * 230, cmd: c[0], rsp: c[1], result: c[2] };
        });
        return {
            flow_state: 1, current_step: 15, current_step_name: names[15],
            sim_state: 1, net_state: 1, tcp_state: 1, pdp_state: 1,
            csq: 26, cereg: 1, sim_slot: slot,
            generation: 1, reset_count: 0, urc_count: 18, at_seq: atLog.length, uptime_ms: 184000,
            ip: '10.12.34.56', ccid: slot === 1 ? '898604681523C0037582' : '898604681523C0037581', imei: '861234567890123',
            model: 'ML3530（预览）', firmware: 'ML3530-V2.1', cclk: '26/12/28,12:00:00+32',
            server_addr: '47.104.250.225:6012', last_error: '',
            steps: steps, at_log: atLog
        };
    }
};

function pad2(n) { return n < 10 ? '0' + n : '' + n; }

/* 构造 21 页出厂默认参数预览数据（严格取自参考工程 save.h/save.c、crypto_get_default_param 与运行时零值） */
function sampleData(bt) {
    var p = findPage(bt);
    var d = {};
    if (p) {
        p.nodes.forEach(function (n) {
            var key = n[2], opt = n[3];
            if (opt && opt.type === 'select') d[key] = 0;
            else if (opt && opt.type === 'switch') d[key] = 0;
            else d[key] = '';
        });
    }
    var preset = {
        systemStatus: { no3: 'ESP32P4-VPN', no2: '1.1.0.20261226', no1: 'A1B2C3D4E5F6071829300001' },
        VACollection: { vol: '0.00', cur: '0.00', power: '0.00', elec: '0.00' },
        sensorCollection: { temp: '0.00℃', humi: '0.0%', pose: '0', door: '关闭', spd: '正常', water: '正常', ld: '0 mA', dcin: '0.00', elock: '已锁定' },
        BeidouData: { bd_num: '0', bd_signal: '0.0 (HDOP)', bd_status: '未定位', bd_lon: '0.000000', bd_lat: '0.000000', bd_dir: '--' },
        gprsSetting: { sign: '--', gprs: '未注册', mode: 'USB RNDIS (UART AT)', usb_link: '未连接', ecm_ip: '--', ecm_gw: '--', ecm_mac: '--', usb_speed: 'USB FS 12Mbps', server: '未连接', server_addr: '47.104.250.225:6012', iccid: '', model: 'ML353', imei: '' },
        networkSetting: { e: '192.168.1.30', f: '255.255.255.0', g: '192.168.1.1', h: '114.114.114.114', L: '02-00-00-00-00-01', i: '0.0.0.0', K: '0.0.0.0', O: '239.255.255.249', P: '65000', bf: '0.0.0.0' },
        caremaSetting: { m: '0.0.0.0', n: '0.0.0.0', o: '0.0.0.0', p: '0.0.0.0', q: '0.0.0.0', r: '0.0.0.0', a_b: 0, b_b: 0, c_b: 0, d_b: 0, e_b: 0, f_b: 0, camera_tran: 0 },
        tunnelSetting: { tun_en: 1, tun_host: '47.95.22.96', tun_port: 7100, tun_token: '9f3c7a1e5b2d', tun_target: 0, tun_state: '未启用', tun_streams: 0, tun_bytes: 0 },
        cameraPhoto: { photo_state: '--', photo_size: 0, photo_path: '--' },
        cryptoSetting: { crypto_en: 0, crypto_alg: 1, crypto_mode: 0, crypto_key: '31323334353637383930616263646566', crypto_iv: '00000000000000000000000000000000', crypto_chip: '离线（未挂载SM4芯片）', crypto_cur: 'SM4' },
        serverset: { D: '47.104.250.225', E: 6012, F: '47.104.250.225', G: 6012, ae: '47.104.250.225', af: 6012, ag: '47.104.250.225', ah: 6012 },
        update_addr: { ba: '47.104.98.214', bb: 8989, bg: '47.104.250.225', bh: 8080 },
        sdStorage: {},
        ThresholdData: { aa: 0, ab: 0, ac: 0, ad: 20, ae: 60, af: 1, ag: 80, ah: 10, ak: '12:00-12:00', am: 25, bc: 0, bd: 0, N: 200, bi: 0, bj: 0, bk: 0 },
        systemSetting: { b: '3', c: '', d: '******', C: '未连接', tran: 2, J: 180 },
        snmp_test: { dev_type: 0, snmp_running: 0, snmp_state_text: '空闲', res_0: '--', res_1: '--', res_2: '--', res_3: '--', res_4: '--', res_5: '--', res_6: '--', onv_0: '--', onv_1: '--', onv_2: '--', onv_3: '--', sw_brand: '--', sw_model: '--', sw_ports: '' },
        system: { sys_update_mode: '0', sys_upload_mode: '0', sys_elock: '已锁定', sys_eth_tcp: '未连接' }
    };
    if (preset[bt]) {
        for (var k in preset[bt]) if (Object.prototype.hasOwnProperty.call(preset[bt], k)) d[k] = preset[bt][k];
    }
    if (bt === 'VACollection') {
        for (var ch = 1; ch <= 8; ch++) {
            d['vol' + ch] = ch <= 6 ? '0.00' : '不支持';
            d['cur' + ch] = ch <= 6 ? '0.00' : '不支持';
            d['power' + ch] = ch <= 6 ? '0.00' : '不支持';
            d['elec' + ch] = ch <= 6 ? '0.00' : '不支持';
        }
    }
    if (bt === 'controllerData') {
        for (var i = 0; i < p.nodes.length; i++) d[p.nodes[i][2]] = '不支持';
    }
    if (bt === 'carema_user') {
        for (var ci = 1; ci <= 6; ci++) {
            d['a' + ci] = ''; d['b' + ci] = ''; d['c' + ci] = 80;
        }
    }
    if (bt === 'snmp_set') {
        p.nodes.forEach(function (n) { d[n[2]] = ''; });
    }
    if (bt === 'sdStorage') {
        var sdVals = {
            sd_cd: '已插入', sd_mnt: '已挂载', sd_type: 'SDHC', sd_cap: '30720 MB', sd_rca: '0x0001',
            sd_cid: 'MID03/PSN12345678', sd_fs: 'FATFS', sd_clu: '32 KB', sd_total: '30400 MB',
            sd_used: '1200 MB', sd_free: '29200 MB', sd_items: '6', sd_pin: 'GPIO46 LOW'
        };
        for (var sk in sdVals) if (Object.prototype.hasOwnProperty.call(sdVals, sk)) d[sk] = sdVals[sk];
    }
    return d;
}

/* ------------------------------- 通用字段与页面渲染 ------------------------------- */
function isReadonlyField(bt, node) {
    if (RO_PAGES[bt]) return true;
    if (node[4] === 1) return true;
    if (RO_FIELDS[bt] && RO_FIELDS[bt][node[2]]) return true;
    return false;
}

function renderFieldHtml(bt, node) {
    var label = node[0], key = node[2], opt = node[3] || {};
    var ro = isReadonlyField(bt, node);
    var hint = FIELD_HINTS[bt] && FIELD_HINTS[bt][key];
    var inner = '';
    if (opt.type === 'select') {
        var opts = opt.options || [];
        var oh = '';
        for (var i = 0; i < opts.length; i++) {
            oh += '<option value="' + i + '">' + esc(opts[i]) + '</option>';
        }
        inner = '<select data-key="' + esc(key) + '"' + (ro ? ' disabled' : '') + '>' + oh + '</select>';
    } else if (opt.type === 'switch') {
        inner = '<div class="mc-switch-line">' +
            '<button type="button" class="mc-switch" id="sw-btn-' + esc(key) + '" onclick="MCU.onSwitchToggle(\'' + esc(key) + '\')" title="点击触发断电复位"><span class="mc-knob"></span></button>' +
            '<input type="hidden" data-key="' + esc(key) + '" value="0">' +
            '<span class="mc-switch-txt" id="sw-txt-' + esc(key) + '">关</span></div>';
    } else {
        var inputId = 'fld-' + esc(bt) + '-' + esc(key);
        if (bt === 'systemSetting' && key === 'a') {
            inner = '<div class="input-with-btn"><input type="text" id="' + inputId + '" data-key="' + esc(key) + '" placeholder="YYYY-MM-DD HH:MM:SS">' +
                '<button type="button" class="btn btn-sm" onclick="MCU.fillPcTime()">填入电脑时间</button></div>';
        } else {
            inner = '<input type="text" id="' + inputId + '" data-key="' + esc(key) + '"' + (ro ? ' readonly' : '') + '>';
        }
    }
    return '<label class="field">' +
        '<span class="fld-label">' + esc(label) + (ro && opt.type !== 'switch' ? '<em class="ro-tag">只读</em>' : '') + '</span>' +
        inner +
        (hint ? '<span class="field-sub">' + esc(hint) + '</span>' : '') +
        '</label>';
}

function renderGroupsHtml(page) {
    var bt = page.btntype;
    var nodesByKey = {};
    page.nodes.forEach(function (n) { nodesByKey[n[2]] = n; });
    var used = {};
    var cards = [];

    function makeCard(title, keys) {
        var h = '';
        keys.forEach(function (k) {
            if (nodesByKey[k] && !used[k]) {
                used[k] = true;
                h += renderFieldHtml(bt, nodesByKey[k]);
            }
        });
        if (!h) return;
        cards.push('<div class="card"><div class="card-title">' + esc(title) + '</div><div class="fields-auto">' + h + '</div></div>');
    }

    (GROUPS[bt] || []).forEach(function (g) { makeCard(g.title, g.keys); });

    var remain = [];
    page.nodes.forEach(function (n) { if (!used[n[2]]) remain.push(n[2]); });
    if (remain.length > 0) makeCard(bt === 'controllerData' ? '控制器参数（未接控制器时与单片机一致显示“不支持”）' : '参数', remain);

    var wrapClass = GRID2_GROUP_PAGES[bt] ? 'grid-2 cards-grid' : 'stack-cards';
    return '<div class="' + wrapClass + '">' + cards.join('') + '</div>';
}

function renderSpecialPageBody(page) {
    var bt = page.btntype;
    if (bt === 'VACollection') {
        var rows = '';
        for (var ch = 1; ch <= 8; ch++) {
            rows += '<tr><td><b>通道 ' + ch + '</b>' + (ch >= 7 ? ' <span class="hint">(超出本机6路)</span>' : '') + '</td>' +
                '<td class="va-cell" data-key="vol' + ch + '">--</td>' +
                '<td class="va-cell" data-key="cur' + ch + '">--</td>' +
                '<td class="va-cell" data-key="power' + ch + '">--</td>' +
                '<td class="va-cell" data-key="elec' + ch + '">--</td></tr>';
        }
        return '<div class="va-kpi-grid">' +
            '<div class="kpi"><div class="kpi-label">总电压(V)</div><div class="kpi-val" data-key="vol">--</div></div>' +
            '<div class="kpi"><div class="kpi-label">总电流(mA)</div><div class="kpi-val" data-key="cur">--</div></div>' +
            '<div class="kpi"><div class="kpi-label">总功率(W)</div><div class="kpi-val" data-key="power">--</div></div>' +
            '<div class="kpi"><div class="kpi-label">总用电量(Wh)</div><div class="kpi-val" data-key="elec">--</div></div>' +
            '</div>' +
            '<div class="card"><div class="card-title">1~8 通道电量明细（本机硬件为 6 路，第 7/8 路按参考显示“不支持”）</div>' +
            '<div class="table-wrap"><table class="va-table"><thead><tr><th>通道</th><th>电压(V)</th><th>电流(mA)</th><th>功率(W)</th><th>用电量(Wh)</th></tr></thead><tbody>' +
            rows + '</tbody></table></div></div>';
    }
    if (bt === 'switchStatus') {
        var scards = '';
        for (var i = 1; i <= 8; i++) {
            var ctl = (i <= 3);
            var actBtns = '';
            if (ctl) {
                actBtns = '<div class="relay-actions">' +
                    '<button type="button" class="btn btn-sm btn-primary" onclick="MCU.onRelayAct(' + i + ',1)">开</button>' +
                    '<button type="button" class="btn btn-sm" onclick="MCU.onRelayAct(' + i + ',2)">关</button>' +
                    '<button type="button" class="btn btn-sm btn-danger" onclick="MCU.onRelayAct(' + i + ',3)">重启</button>' +
                    '</div>';
            } else {
                actBtns = '<div class="relay-actions">' +
                    '<button type="button" class="btn btn-sm" disabled>开</button>' +
                    '<button type="button" class="btn btn-sm" disabled>关</button>' +
                    '<button type="button" class="btn btn-sm" disabled>重启</button>' +
                    '</div>';
            }
            scards += '<div class="switch-card" id="relay-card-sw' + i + '">' +
                '<div class="relay-head"><div><div class="switch-title">继电器 ' + i + '</div>' +
                '<div class="hint">' + (ctl ? '开=吸合 / 关=断开 / 重启=断电 15s 复位' : '超出本机控制板 3 路输出范围') + '</div></div>' +
                '<div class="mc-switch-line"><input type="hidden" data-key="sw' + i + '" value="0">' +
                '<span class="mc-switch-txt" id="sw-txt-sw' + i + '">当前：关</span></div></div>' +
                actBtns + '</div>';
        }
        return '<div class="alert alert-info">本 ESP32-P4 板经控制板 0xD1 控制前 3 路继电器，每路支持三种动作：“开”吸合供电、“关”断开放电、“重启”执行真实的断电 15 秒复位（摄像机重启）动作；第 4~8 路未接控制板输出。</div>' +
            '<div class="switch-grid">' + scards + '</div>';
    }
    var html = renderGroupsHtml(page);

    if (bt === 'cameraPhoto') {
        html += '<div class="card mt16"><div class="card-head-row"><span class="card-title">最新照片预览</span>' +
            '<button class="btn btn-sm" onclick="MCU.loadPhotoPreview()">加载 / 刷新图片</button></div>' +
            '<div id="photo-tip" class="hint mb8">提示：点击上方“拍照”成功后自动刷新预览；照片同时写入设备 SD 卡。</div>' +
            '<div class="photo-wrap"><img id="photo-img" alt="暂无照片" class="hidden"></div></div>';
    } else if (bt === 'caremaSetting') {
        html += '<div class="card mt16"><div class="card-head-row"><span class="card-title">ONVIF 局域网摄像机搜索（辅助填参）</span>' +
            '<div class="btn-row"><button class="btn btn-sm btn-primary" onclick="MCU.searchOnvif()">开始 ONVIF 搜索</button>' +
            '<button class="btn btn-sm" onclick="MCU.refreshOnvifBox()">刷新结果</button></div></div>' +
            '<div class="hint mb12">点击“开始 ONVIF 搜索”后，设备通过有线网络发现局域网摄像机；在下方点击“填入空槽”会自动填入上方空闲的摄像机 IP 与品牌，确认后点上方“保存”写入参数。</div>' +
            '<div id="onvif-list-box"><div class="hint">尚未刷新结果，点击“刷新结果”查看已发现的摄像机。</div></div></div>';
    } else if (bt === 'snmp_test') {
        var ipcLabels = ['品牌', '型号', '序列号', 'CPU使用率', '内存使用率', '实时码流', 'MAC地址'];
        var rrows = '';
        for (var j = 0; j < 7; j++) {
            rrows += '<tr><td>' + ipcLabels[j] + '</td><td class="va-cell" data-extra-key="res_' + j + '">--</td></tr>';
        }
        html += '<div class="card mt16"><div class="card-title">SNMP 实时查询结果（选择设备类型后点击右上角“发送”）</div>' +
            '<div class="kv-grid">' +
            '<div class="kv-item"><span class="k">当前状态机</span><span class="v" data-extra-key="snmp_state_text">--</span></div>' +
            '<div class="kv-item"><span class="k">任务运行标志</span><span class="v" data-extra-key="snmp_running">--</span></div>' +
            '</div>' +
            '<div class="table-wrap mt12"><table class="va-table"><thead><tr><th style="width:220px">IPC 查询项</th><th>查询返回值</th></tr></thead><tbody>' + rrows + '</tbody></table></div>' +
            '<div class="mt12"><div class="card-title">交换机扩展信息</div><div class="kv-grid">' +
            '<div class="kv-item"><span class="k">品牌</span><span class="v" data-extra-key="sw_brand">--</span></div>' +
            '<div class="kv-item"><span class="k">型号</span><span class="v" data-extra-key="sw_model">--</span></div>' +
            '<div class="kv-item wide-kv"><span class="k">端口状态序列</span><span class="v" data-extra-key="sw_ports">--</span></div>' +
            '</div></div></div>';
    } else if (bt === 'system') {
        html += '<div class="card mt16"><div class="card-title">当前系统状态</div><div class="kv-grid">' +
            '<div class="kv-item"><span class="k">升级模式</span><span class="v" data-extra-key="sys_update_mode">--</span></div>' +
            '<div class="kv-item"><span class="k">上传模式</span><span class="v" data-extra-key="sys_upload_mode">--</span></div>' +
            '<div class="kv-item"><span class="k">电磁锁状态</span><span class="v" data-extra-key="sys_elock">--</span></div>' +
            '<div class="kv-item"><span class="k">有线平台 TCP</span><span class="v" data-extra-key="sys_eth_tcp">--</span></div>' +
            '</div></div>' +
            '<div class="card mt16"><div class="card-title">OTA 固件升级（写入备用分区，成功校验后才切换启动）</div>' +
            '<div class="kv-grid">' +
            '<div class="kv-item"><span class="k">升级状态</span><span class="v" id="ota-state-text">--</span></div>' +
            '<div class="kv-item"><span class="k">进度</span><span class="v" id="ota-progress-text">--</span></div>' +
            '<div class="kv-item wide-kv"><span class="k">分区 / 版本</span><span class="v" id="ota-part-text">--</span></div>' +
            '<div class="kv-item wide-kv"><span class="k">详细信息</span><span class="v" id="ota-msg-text">--</span></div>' +
            '</div>' +
            '<div style="background:#e5e7eb;border-radius:6px;height:12px;overflow:hidden;margin:10px 0 16px">' +
            '<div id="ota-progress-bar" style="background:#2563eb;height:100%;width:0%;transition:width .3s"></div></div>' +
            '<div class="hint" style="margin-bottom:6px">方式一：本机网页直传标准固件（直接选择编译生成的 Demo.bin，不要选压缩包）</div>' +
            '<div style="display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-bottom:14px">' +
            '<input type="file" id="ota-file-input" accept=".bin,application/octet-stream">' +
            '<button type="button" class="btn btn-primary" onclick="MCU.startOtaUpload()">上传并升级</button></div>' +
            '<div class="hint" style="margin-bottom:6px">方式二：从 HTTP 地址拉取标准 Demo.bin（支持 http://，不支持 https://）</div>' +
            '<div style="display:flex;flex-wrap:wrap;gap:8px;align-items:center">' +
            '<input type="text" id="ota-url-input" placeholder="http://192.168.1.10:8080/Demo.bin" style="flex:1;min-width:220px">' +
            '<select id="ota-url-channel"><option value="auto">自动选网</option><option value="eth">有线网络</option><option value="gprs">4G 网络</option></select>' +
            '<button type="button" class="btn btn-primary" onclick="MCU.startOtaUrl()">URL 拉取升级</button>' +
            '<button type="button" class="btn btn-danger" onclick="MCU.cancelOta()">取消升级</button></div></div>' +
            '<div class="card mt16"><div class="card-title">操作说明</div><div class="hint">' +
            '• “系统升级-有线 / 无线”从升级服务器拉取 info.txt + crc.bin；升级进度与结果实时显示在上方“OTA 固件升级”卡片。<br>' +
            '• 本机上传或 URL 拉取成功后设备会自动重启并切换分区；若下载失败、校验失败或被取消，仍从原固件正常启动。<br>' +
            '• “打印日志内容 / 打印日志文件信息 / 打印mib”输出到设备串口控制台；登录本 Web 后也可查看状态。<br>' +
            '• “擦除存储”在本机映射为擦除内部 logs 日志分区后自动重启（不擦除 NVS 参数区）；“摄像机搜索”触发 ONVIF 搜索，结果可在“摄像头参数”页查看。</div></div>';
    } else if (bt === 'controllerData') {
        html = '<div class="alert alert-info">本机未连接太阳能控制器，以下 25 项参数与单片机参考固件一致显示“不支持”。</div>' + html;
    } else if (bt === 'gprsSetting') {
        html = '<div class="alert alert-info">本机 4G 模组数据面采用 USB RNDIS 网卡（USB FS，GPIO26/27），AT 控制通道为 UART4（espressif/esp_modem 组件）；上方“ECM IP / ECM网关 / ECM MAC”字段在本模式下展示实际 RNDIS 网卡的 IP、网关与 MAC；完整初始化步骤与 AT 指令日志请查看“4G 流程”页签。</div>' + html;
    } else if (bt === 'modemFlow') {
        html = '<div class="alert alert-info">4G 模组每个流程（开机 → AT 检测 → 选卡 → SIM → ICCID → CFUN → CEREG → CCLK → CGACT → PDP → IP → 型号/IMEI → CSQ → 平台 TCP → 数据收发 → 断链复位）实时展示，数据每 2 秒自动刷新。点击页面右上角“切换插卡SIM1 / 切换贴片卡SIM2”可手动切换外置插卡与贴片卡（切换后模组重新选卡注册，首选卡槽掉电保存）。</div>' +
            '<div class="card mt16"><div class="card-title">模组实时状态（参考“无线网络”字段）</div><div id="modem-flow-summary" class="kv-grid"></div></div>' +
            '<div class="card mt16"><div class="card-title">4G 初始化与平台通信流程（18 步）</div><div id="modem-flow-steps" class="flow-steps"></div></div>' +
            '<div class="card mt16"><div class="card-title">AT 指令实时日志（最近 32 条）</div>' +
            '<div class="table-wrap"><table class="va-table"><thead><tr><th>序号</th><th>时刻</th><th>AT 指令</th><th>模组应答</th><th>结果</th></tr></thead><tbody id="modem-at-log"></tbody></table></div></div>';
    }
    return html;
}

function buildShell() {
    var navHtml = '', panesHtml = '';
    MCU_PAGES.forEach(function (p, idx) {
        var bt = p.btntype;
        navHtml += '<button type="button" class="nav-item" id="nav-' + esc(bt) + '" onclick="UI.switchTab(\'' + esc(bt) + '\')">' + esc(p.label) + '</button>';
        panesHtml += '<section id="pane-' + esc(bt) + '" class="tab-pane">' + renderSpecialPageBody(p) + '</section>';
    });
    el('nav').innerHTML = navHtml;
    el('page-host').innerHTML = panesHtml;
}

/* ------------------------------- 数据填充与收集 ------------------------------- */
function fillFieldsInRoot(root, data, keysFilter) {
    if (!root || !data) return;
    var inputs = root.querySelectorAll('[data-key]');
    for (var i = 0; i < inputs.length; i++) {
        var inp = inputs[i];
        var key = inp.getAttribute('data-key');
        if (keysFilter && keysFilter.indexOf(key) < 0) continue;
        if (!Object.prototype.hasOwnProperty.call(data, key)) continue;
        var val = data[key];
        if (inp.type === 'hidden' && inp.closest('.mc-switch-line')) {
            var on = (String(val) === '1');
            inp.value = on ? '1' : '0';
            var btn = el('sw-btn-' + key);
            var txt = el('sw-txt-' + key);
            if (btn) btn.classList.toggle('on', on);
            if (txt) txt.textContent = on ? '当前：开' : '当前：关';
            var card = el('relay-card-' + key);
            if (card) card.classList.toggle('relay-on', on);
            continue;
        }
        if (inp.tagName === 'INPUT' || inp.tagName === 'SELECT') {
            if (document.activeElement === inp && !roEffective(inp)) continue;
            var sv = (val === null || val === undefined) ? '' : String(val);
            if (inp.tagName === 'SELECT') {
                if (inp.value !== sv && inp.selectedIndex !== parseInt(sv, 10)) {
                    inp.value = sv;
                }
            } else {
                if (inp.value !== sv) inp.value = sv;
            }
        } else {
            inp.textContent = (val === null || val === undefined) ? '' : String(val);
        }
    }
    var extras = root.querySelectorAll('[data-extra-key]');
    for (var j = 0; j < extras.length; j++) {
        var ek = extras[j].getAttribute('data-extra-key');
        if (Object.prototype.hasOwnProperty.call(data, ek)) extras[j].textContent = String(data[ek]);
    }
}
function roEffective(inp) { return inp.hasAttribute('readonly') || inp.disabled; }

function collectEditableFields(bt) {
    var page = findPage(bt);
    var payload = { cmd: '' };
    if (!page) return payload;
    var root = el('pane-' + bt);
    page.nodes.forEach(function (n) {
        var key = n[2], opt = n[3] || {};
        if (opt.type === 'switch') return;
        if (isReadonlyField(bt, n)) return;
        if (bt === 'systemSetting' && key === 'a') {
            var ainp = root.querySelector('[data-key="a"]');
            if (!ainp || ainp.getAttribute('data-touched') !== '1') return;
        }
        var f = root.querySelector('[data-key="' + key + '"]');
        if (f) payload[key] = f.value;
    });
    return payload;
}

/* ------------------------------- 4G 流程页渲染 ------------------------------- */
function flowStateText(st) {
    if (st === 2) return '<span class="badge badge-green">成功</span>';
    if (st === 1) return '<span class="badge badge-blue">进行中</span>';
    if (st === 3) return '<span class="badge badge-red">失败</span>';
    return '<span class="badge badge-gray">等待</span>';
}
function flowResultText(res) {
    if (Number(res) === 0) return '<span class="badge badge-green">OK</span>';
    if (Number(res) === 1) return '<span class="badge badge-red">FAIL</span>';
    return '<span class="badge badge-amber">TIMEOUT</span>';
}
function fmtUptimeShort(ms) {
    var s = Math.floor((Number(ms) || 0) / 1000);
    return pad2(Math.floor(s / 3600)) + ':' + pad2(Math.floor((s % 3600) / 60)) + ':' + pad2(s % 60);
}
function kvHtml(pairs) {
    return (pairs || []).map(function (p) {
        return '<div class="kv-item"><span class="k">' + p[0] + '</span><span class="v">' + p[1] + '</span></div>';
    }).join('');
}
function renderModemFlow(d) {
    var sum = el('modem-flow-summary'), steps = el('modem-flow-steps'), log = el('modem-at-log');
    if (!sum || !steps || !log) return;
    var flowTxt = Number(d.flow_state) === 1 ? '<span class="badge badge-green">就绪</span>' :
                  (Number(d.flow_state) === 2 ? '<span class="badge badge-red">异常重试</span>' : '<span class="badge badge-blue">初始化中</span>');
    sum.innerHTML = kvHtml([
        ['当前流程', esc(d.current_step_name || '--')],
        ['整体状态', flowTxt],
        ['通信模式', esc(d.mode || 'UART AT (esp_modem)')],
        ['信息强度 CSQ', esc(d.csq === undefined ? '--' : d.csq)],
        ['网络注册 CEREG', esc(d.cereg === undefined ? '--' : d.cereg)],
        ['PDP 状态', Number(d.pdp_state) === 1 ? '<span class="badge badge-green">已激活</span>' : '未激活'],
        ['本地 IP', esc(d.ip || '--')],
        ['平台连接', Number(d.tcp_state) === 1 ? '<span class="badge badge-green">已连接</span>' : '<span class="badge badge-amber">未连接</span>'],
        ['平台地址', esc(d.server_addr || '--')],
        ['SIM 卡槽', Number(d.sim_slot) === 0 ? '外置卡 SIM1 (USIM0)' :
                    (Number(d.sim_slot) === 1 ? '贴片卡 SIM2 (USIM1)' : '未确定')],
        ['SIM 卡 ICCID', esc(d.ccid || '--')],
        ['模块型号', esc(d.model || '--')],
        ['固件版本', esc(d.firmware || '--')],
        ['模块 IMEI', esc(d.imei || '--')],
        ['模组时间 CCLK', esc(d.cclk || '--')],
        ['复位次数 / 自重启代数', esc(d.reset_count || 0) + ' / ' + esc(d.generation || 0)],
        ['已处理 URC / AT 指令数', esc(d.urc_count || 0) + ' / ' + esc(d.at_seq || 0)],
        ['流程运行时长', fmtUptimeShort(d.uptime_ms)],
        ['最近异常', esc(d.last_error || '无')]
    ]);
    var sHtml = '';
    (d.steps || []).forEach(function (st, idx) {
        var cls = 'flow-step s' + Number(st.state);
        sHtml += '<div class="' + cls + '">' +
            '<span class="flow-idx">' + (idx + 1) + '</span>' +
            '<span class="flow-name">' + esc(st.name) + '</span>' +
            '<span class="flow-detail">' + esc(st.detail || '--') + '</span>' +
            '<span class="flow-badge">' + flowStateText(st.state) + '</span>' +
            '</div>';
    });
    steps.innerHTML = sHtml || '<div class="hint">暂无流程数据</div>';
    var lHtml = '';
    (d.at_log || []).forEach(function (e) {
        lHtml += '<tr><td>#' + esc(e.seq) + '</td><td>' + fmtUptimeShort(e.time_ms) + '</td>' +
            '<td class="mono">' + esc(e.cmd) + '</td><td class="mono">' + esc(e.rsp) + '</td>' +
            '<td>' + flowResultText(e.result) + '</td></tr>';
    });
    log.innerHTML = lHtml || '<tr><td colspan="5" class="hint">暂无 AT 指令记录</td></tr>';
}

/* ------------------------------- MCU 页面业务方法 ------------------------------- */
var MCU = {
    loadModemFlow: function (silent) {
        var req = g_preview_mode
            ? Promise.resolve({ ok: true, data: Preview.modemFlowData() })
            : apiRequest('GET', '/api/modem/flow');
        return req.then(function (res) {
            renderModemFlow(res.data || res);
            var now = new Date();
            if (el('last-refresh')) el('last-refresh').textContent = '最后刷新：' + pad2(now.getHours()) + ':' + pad2(now.getMinutes()) + ':' + pad2(now.getSeconds());
        }).catch(function (err) {
            if (!silent) toast('读取 4G 流程失败：' + err.message, 'err');
        });
    },
    loadOtaStatus: function (silent) {
        var stNames = ['空闲', '升级中', '成功', '失败'];
        var modeNames = ['-', '有线服务器', '4G 服务器', 'URL 拉取', '本机上传'];
        return apiRequest('GET', '/api/ota').then(function (d) {
            var stateEl = el('ota-state-text');
            if (!stateEl) return;
            var st = Number(d.state) || 0;
            var pct = Number(d.percent) || 0;
            var txt = (stNames[st] || String(st)) + '（' + (modeNames[d.mode] || ('模式' + d.mode)) + '）';
            if (st === 1 && Number(d.total) > 0) txt += ' ' + pct + '%';
            stateEl.textContent = txt;
            el('ota-progress-text').textContent = (Number(d.total) > 0 ? pct + '%' : (Number(d.written) > 0 ? (Math.round(Number(d.written) / 1024) + ' KB') : '--')) +
                '（已写 ' + Number(d.written || 0).toLocaleString() + ' B' + (Number(d.total) > 0 ? ' / 共 ' + Number(d.total).toLocaleString() + ' B' : '') + '）';
            el('ota-part-text').textContent = '运行 ' + (d.run_part || '-') + ' / 下次启动 ' + (d.boot_part || '-') +
                ' / 升级目标 ' + (d.next_part || '-') + '（分区上限 ' + (Math.round(Number(d.part_size || 0) / 10485.76) / 100) + ' MB），版本 ' + (d.version || '--');
            var msg = d.message || '';
            if (d.error_code && st === 3) msg = '[错误码 ' + d.error_code + '] ' + msg;
            el('ota-msg-text').textContent = msg || '--';
            el('ota-progress-bar').style.width = (Number(d.total) > 0 ? pct : (st === 1 ? 5 : (st === 2 ? 100 : 0))) + '%';
            el('ota-progress-bar').style.background = (st === 3) ? '#dc2626' : ((st === 2) ? '#16a34a' : '#2563eb');
        }).catch(function (err) {
            if (!silent) toast('读取 OTA 状态失败：' + err.message, 'err');
        });
    },
    startOtaUpload: function () {
        var self = this;
        var inp = el('ota-file-input');
        var f = (inp && inp.files && inp.files[0]) ? inp.files[0] : null;
        if (!f) { toast('请先选择固件文件 Demo.bin', 'err'); return; }
        if (!/\.bin$/i.test(f.name)) { toast('请上传未压缩的 .bin 固件（build/Demo.bin）', 'err'); return; }
        if (f.size < 256 || f.size > 2 * 1024 * 1024) { toast('固件大小异常（须小于 OTA 分区 2MB）', 'err'); return; }
        if (!window.confirm('确认上传 ' + f.name + '（' + Math.round(f.size / 1024) + ' KB）并升级固件？升级成功后设备将自动重启。')) return;
        self._uploading = true;
        var bar = el('ota-progress-bar');
        var stText = el('ota-state-text');
        var pgText = el('ota-progress-text');
        if (stText) stText.textContent = '本机上传中…';
        var xhr = new XMLHttpRequest();
        xhr.open('POST', '/api/ota/upload', true);
        xhr.timeout = 180000;
        xhr.setRequestHeader('Content-Type', 'application/octet-stream');
        var tok = getToken();
        if (tok) xhr.setRequestHeader('Authorization', 'Bearer ' + tok);
        xhr.upload.onprogress = function (ev) {
            if (ev.lengthComputable && bar && pgText) {
                var p = Math.round(ev.loaded * 100 / ev.total);
                bar.style.width = p + '%';
                bar.style.background = '#2563eb';
                pgText.textContent = '网络发送 ' + p + '%（' + Math.round(ev.loaded / 1024) + ' / ' + Math.round(ev.total / 1024) + ' KB），设备端同步写入 Flash';
            }
        };
        xhr.onload = function () {
            self._uploading = false;
            var d = null;
            try { d = JSON.parse(xhr.responseText); } catch (e) {}
            if (xhr.status >= 200 && xhr.status < 300 && d && d.ok) {
                if (bar) { bar.style.width = '100%'; bar.style.background = '#16a34a'; }
                if (stText) stText.textContent = '上传校验成功，设备即将重启（约 3~10 秒后恢复）';
                toast('固件校验通过，设备即将重启升级！', 'ok');
                setTimeout(function () { self.loadOtaStatus(true); }, 12000);
            } else {
                var msg = (d && (d.error || d.msg)) ? (d.error || d.msg) : ('HTTP ' + xhr.status);
                toast('升级失败：' + msg, 'err');
                if (stText) stText.textContent = '升级失败（当前固件继续运行）';
                setTimeout(function () { self.loadOtaStatus(true); }, 1500);
            }
        };
        xhr.onerror = function () {
            self._uploading = false;
            toast('上传连接异常中断，设备端已自动中止写入并保留原固件；如设备正在重启请稍后刷新页面', 'err');
            setTimeout(function () { self.loadOtaStatus(true); }, 5000);
        };
        xhr.ontimeout = function () {
            self._uploading = false;
            toast('上传超时', 'err');
            self.loadOtaStatus(true);
        };
        xhr.send(f);
    },
    startOtaUrl: function () {
        var self = this;
        var uEl = el('ota-url-input');
        var cEl = el('ota-url-channel');
        var url = uEl ? uEl.value.replace(/^\s+|\s+$/g, '') : '';
        var ch = cEl ? cEl.value : 'auto';
        if (url.indexOf('http://') !== 0) { toast('请输入 http:// 开头的固件地址（不支持 https://）', 'err'); return; }
        if (!window.confirm('确认从 ' + url + ' 拉取固件升级？成功后设备自动重启。')) return;
        apiRequest('POST', '/api/ota/url', { url: url, channel: ch }).then(function () {
            toast('URL 升级任务已启动', 'ok');
            self.loadOtaStatus(false);
        }).catch(function (err) {
            toast('启动 URL 升级失败：' + err.message, 'err');
        });
    },
    cancelOta: function () {
        var self = this;
        apiRequest('POST', '/api/ota/cancel', {}).then(function () {
            toast('已发送取消请求（将在下一个数据块边界安全停止）', 'info');
            self.loadOtaStatus(true);
        }).catch(function (err) {
            toast('取消请求失败：' + err.message, 'err');
        });
    },
    loadPage: function (bt, silent) {
        var self = this;
        if (bt === 'modemFlow') return this.loadModemFlow(silent);
        if (g_loading_page[bt]) return Promise.resolve();
        g_loading_page[bt] = true;
        return apiRequest('GET', '/api/mcu/page?p=' + encodeURIComponent(bt)).then(function (res) {
            var data = res.data || {};
            g_page_cache[bt] = data;
            fillFieldsInRoot(el('pane-' + bt), data, null);
            if (bt === 'system' && !self._uploading) self.loadOtaStatus(true);
            g_loading_page[bt] = false;
            var now = new Date();
            if (el('last-refresh')) el('last-refresh').textContent = '最后刷新：' + pad2(now.getHours()) + ':' + pad2(now.getMinutes()) + ':' + pad2(now.getSeconds());
        }).catch(function (err) {
            g_loading_page[bt] = false;
            if (!silent) toast('读取页面数据失败：' + err.message, 'err');
        });
    },
    pollLiveOnly: function (bt) {
        var cfg = POLL_PAGES[bt];
        if (!cfg || g_page_poll_busy) return;   /* 上一轮未完成不重叠发请求，防止慢响应时撑满会话槽 */
        var self = this;
        var p;
        if (bt === 'modemFlow' || cfg.extra) {
            p = this.loadPage(bt, true);
        } else {
            p = apiRequest('GET', '/api/mcu/page?p=' + encodeURIComponent(bt)).then(function (res) {
                var data = res.data || {};
                fillFieldsInRoot(el('pane-' + bt), data, cfg.all ? null : cfg.keys);
                if (bt === 'cameraPhoto' && data.photo_state === 'READY') {
                    var img = el('photo-img');
                    if (img && !img.getAttribute('data-loaded-size') && Number(data.photo_size) > 0) {
                        self.loadPhotoPreview();
                    }
                }
            }).catch(function () {});
        }
        g_page_poll_busy = true;
        Promise.resolve(p).then(function () { g_page_poll_busy = false; }, function () { g_page_poll_busy = false; });
    },
    sendCmd: function (payload) {
        return apiRequest('POST', '/api/mcu/cmd', payload);
    },
    onButton: function (bt, action, btn) {
        var self = this;
        if (g_busy_cmd) { toast('操作正在执行中，请稍候…', 'info'); return; }
        if (LOCAL_REFRESH_CMDS[action]) {
            this.loadPage(bt, false).then(function () {
                toast('状态已刷新');
                if (bt === 'cameraPhoto') self.loadPhotoPreview();
            });
            return;
        }
        if (CONFIRM_TEXT[action] && !window.confirm(CONFIRM_TEXT[action])) return;

        var payload = SAVE_CMDS[action] ? collectEditableFields(bt) : { cmd: '' };
        payload.cmd = action;
        if (action === 'set_save' && payload.d && payload.d !== '******' && !passwordStrengthOk(payload.d)) {
            window.alert(PWD_FORMAT_MSG);
            return;
        }
        g_busy_cmd = true;

        if (btn && btn.tagName === 'BUTTON') { btn.disabled = true; }

        return this.sendCmd(payload).then(function (res) {
            g_busy_cmd = false;
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            toast(res.msg || '操作成功');
            if (action === 'reboot' || action === 'eacres') {
                el('net-badge').className = 'badge badge-amber';
                el('net-badge').textContent = '设备正在重启…';
                setTimeout(function () { location.reload(); }, 12000);
                return;
            }
            if (action === 'reset') {
                setTimeout(function () { self.loadPage(bt, true); }, 600);
                return;
            }
            if (action === 'carema') {
                toast('ONVIF 搜索已下发，可在“摄像头参数”页点击“刷新结果”查看发现设备', 'info');
            }
            setTimeout(function () {
                self.loadPage(bt, true).then(function () {
                    if (action === 'photo_take') setTimeout(function () { self.loadPhotoPreview(); }, 200);
                });
            }, 250);
            if (action === 'photo_take' && bt === 'cameraPhoto') {
                /* 抓拍存 SD + HTTP 上传平台在后台异步执行，分多次延迟刷新页面直至上传完成（覆盖 4G 兜底约 26s 场景） */
                [1500, 4000, 8000, 14000, 20000, 28000, 38000].forEach(function (ms) {
                    setTimeout(function () { self.loadPage(bt, true); }, ms);
                });
            }
        }).catch(function (err) {
            g_busy_cmd = false;
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            if (err.status === 401) {
                UI.openLogin('登录已过期，请重新登录后再执行操作');
            } else {
                toast(err.message || '操作失败', 'err');
            }
        });
    },
    onRelayAct: function (ch, act) {
        if (g_busy_cmd) { toast('操作正在执行中，请稍候…', 'info'); return; }
        if (act === 3 && !window.confirm('确认对继电器 ' + ch + ' 执行断电重启（断电 15 秒复位）？')) return;
        var body = { cmd: 'switch' };
        body['sw' + ch + '_act'] = act;
        var self = this;
        apiRequest('POST', '/api/mcu/cmd', body).then(function (res) {
            toast(res.msg || '继电器指令已发送');
            setTimeout(function () { self.loadPage('switchStatus', true); }, 400);
        }).catch(function (err) {
            if (err.status === 401) UI.openLogin('请先登录后再操作继电器');
            else toast(err.message, 'err');
        });
    },
    onSwitchToggle: function (key) {
        if (g_busy_cmd) return;
        var hidden = el('pane-' + g_current_bt).querySelector('[data-key="' + key + '"]');
        var next = (hidden && hidden.value === '1') ? '1' : '1'; /* 每次点击均请求一次断电复位脉冲 */
        var body = { cmd: 'switch' };
        body[key + '_switch'] = next;
        var self = this;
        apiRequest('POST', '/api/mcu/cmd', body).then(function (res) {
            toast(res.msg || '开关指令已发送');
            setTimeout(function () { self.loadPage('switchStatus', true); }, 300);
        }).catch(function (err) {
            if (err.status === 401) UI.openLogin('请先登录后再操作开关');
            else toast(err.message, 'err');
        });
    },
    fillPcTime: function () {
        var inp = el('pane-systemSetting').querySelector('[data-key="a"]');
        if (!inp) return;
        var n = new Date();
        inp.value = n.getFullYear() + '-' + pad2(n.getMonth() + 1) + '-' + pad2(n.getDate()) + ' ' + pad2(n.getHours()) + ':' + pad2(n.getMinutes()) + ':' + pad2(n.getSeconds());
        inp.setAttribute('data-touched', '1');
        toast('已填入电脑当前时间，点击“保存”下发到设备', 'info');
    },
    loadPhotoPreview: function () {
        var tip = el('photo-tip'), img = el('photo-img');
        if (!img) return;
        if (g_preview_mode) {
            if (tip) tip.textContent = '本地预览模式无真实摄像头照片流（连接到设备后可查看实拍 JPEG）';
            toast('本地预览模式无真实图像数据', 'info');
            return;
        }
        fetch('/api/mcu/photo.jpg?t=' + Date.now(), {
            headers: { 'Authorization': 'Bearer ' + getToken() }, cache: 'no-store'
        }).then(function (r) {
            if (!r.ok) throw new Error('尚未拍摄到照片（HTTP ' + r.status + '）');
            return r.blob();
        }).then(function (blob) {
            var url = URL.createObjectURL(blob);
            img.onload = function () { URL.revokeObjectURL(url); };
            img.src = url;
            img.classList.remove('hidden');
            img.setAttribute('data-loaded-size', String(blob.size));
            if (tip) tip.textContent = '已加载最新照片（' + blob.size + ' 字节）';
        }).catch(function (err) {
            if (tip) tip.textContent = err.message;
        });
    },
    searchOnvif: function () {
        var self = this;
        apiRequest('POST', '/api/cameras/search', {}).then(function () {
            toast('已启动 ONVIF 搜索，约 10~20 秒内陆续发现设备');
            self.refreshOnvifBox();
            if (g_onvif_timer) clearInterval(g_onvif_timer);
            var cnt = 0;
            g_onvif_timer = setInterval(function () {
                cnt++;
                self.refreshOnvifBox();
                if (cnt >= 6) { clearInterval(g_onvif_timer); g_onvif_timer = null; }
            }, 4000);
        }).catch(function (err) {
            toast('ONVIF 搜索启动失败：' + err.message, 'err');
        });
    },
    refreshOnvifBox: function () {
        apiRequest('GET', '/api/cameras').then(function (res) {
            var box = el('onvif-list-box');
            if (!box) return;
            var list = res.discovered || [];
            if (list.length === 0) {
                box.innerHTML = '<div class="hint">暂未发现摄像机（确认网线已连接、摄像机与设备在同一局域网），可稍后点击“刷新结果”。</div>';
                return;
            }
            var rows = '';
            for (var i = 0; i < list.length; i++) {
                var d = list[i];
                var bname = d.brand === 0 ? '海康' : (d.brand === 1 ? '大华' : '其他');
                rows += '<tr><td>' + (i + 1) + '</td><td>' + esc(d.ip) + '</td><td>' + esc(bname) + '</td><td>' + esc(d.model || '') + '</td><td>' + esc(d.mac || '') + '</td>' +
                    '<td><button class="btn btn-sm btn-primary" onclick="MCU.fillDiscovered(\'' + esc(d.ip) + '\',' + Number(d.brand || 0) + ')">填入空槽</button></td></tr>';
            }
            box.innerHTML = '<div class="table-wrap"><table><thead><tr><th>#</th><th>IP 地址</th><th>品牌</th><th>型号</th><th>MAC</th><th>操作</th></tr></thead><tbody>' + rows + '</tbody></table></div>';
        }).catch(function (err) {
            var box = el('onvif-list-box');
            if (box) box.innerHTML = '<div class="err-text">读取发现列表失败：' + esc(err.message) + '</div>';
        });
    },
    fillDiscovered: function (ip, brand) {
        var root = el('pane-caremaSetting');
        var ipKeys = ['m', 'n', 'o', 'p', 'q', 'r'];
        var bKeys = ['a_b', 'b_b', 'c_b', 'd_b', 'e_b', 'f_b'];
        var target = -1;
        for (var i = 0; i < ipKeys.length; i++) {
            var f = root.querySelector('[data-key="' + ipKeys[i] + '"]');
            if (f && (f.value === '' || f.value === '0.0.0.0' || f.value === '--')) { target = i; break; }
        }
        if (target < 0) {
            var dup = -1;
            for (var j = 0; j < ipKeys.length; j++) {
                var f2 = root.querySelector('[data-key="' + ipKeys[j] + '"]');
                if (f2 && f2.value === ip) dup = j;
            }
            if (dup >= 0) { toast('该 IP 已在摄像机 ' + (dup + 1) + ' 槽位中', 'info'); return; }
            toast('6 个摄像机槽位均已配置，请先手动清空一个槽位再填入', 'err');
            return;
        }
        var tf = root.querySelector('[data-key="' + ipKeys[target] + '"]');
        var bf = root.querySelector('[data-key="' + bKeys[target] + '"]');
        if (tf) tf.value = ip;
        if (bf) bf.value = String(brand === 1 ? 1 : 0);
        toast('已填入摄像机 ' + (target + 1) + ' 槽位，确认后请点击页面上方“保存”', 'info');
    }
};

/* ------------------------------- UI 外壳与鉴权 ------------------------------- */
var UI = {
    switchTab: function (bt) {
        var p = findPage(bt);
        if (!p) return;
        g_current_bt = bt;
        for (var i = 0; i < MCU_PAGES.length; i++) {
            var k = MCU_PAGES[i].btntype;
            var nav = el('nav-' + k), pane = el('pane-' + k);
            if (nav) nav.classList.toggle('active', k === bt);
            if (pane) pane.classList.toggle('active', k === bt);
        }
        var head = el('page-head-host');
        var btnsHtml = '';
        (p.btns || []).forEach(function (b) {
            var cls = 'btn';
            if (b[1].indexOf('_save') >= 0 || b[1] === 'snmp_send') cls += ' btn-primary';
            if (b[1] === 'reset' || b[1] === 'eacres') cls += ' btn-danger';
            btnsHtml += '<button type="button" class="' + cls + '" onclick="MCU.onButton(\'' + esc(bt) + '\',\'' + esc(b[1]) + '\',this)">' + esc(b[0]) + '</button>';
        });
        head.innerHTML = '<div class="page-head"><div><h2>' + esc(p.label) + '</h2><div class="hint">btntype: ' + esc(bt) + ' · 参数项与单片机一致</div></div><div class="btn-wrap">' + btnsHtml + '</div></div>';
        this.loadCurrentPage();
    },
    loadCurrentPage: function () {
        if (g_preview_mode) {
            MCU.loadPage(g_current_bt, true).then(function () {
                if (g_current_bt === 'cameraPhoto') MCU.loadPhotoPreview();
            });
        } else {
            MCU.loadPage(g_current_bt, false);
            if (g_current_bt === 'caremaSetting' && getToken()) MCU.refreshOnvifBox();
        }
    },
    refreshAuthBadge: function () {
        var ub = el('user-badge'), ab = el('auth-btn'), pb = el('pwd-btn');
        var logged = g_preview_mode ? Preview.simLogged : !!getToken();
        if (logged) {
            ub.className = 'badge badge-green';
            ub.textContent = g_preview_mode ? 'root（预览模拟）' : 'root（已登录）';
            ab.textContent = '退出登录';
            pb.classList.remove('hidden');
        } else {
            ub.className = 'badge badge-gray';
            ub.textContent = '未登录';
            ab.textContent = '登录';
            pb.classList.add('hidden');
        }
    },
    openLogin: function (errMsg) {
        g_force_pwd_mode = false;
        g_force_old_pwd = '';
        el('login-normal-box').classList.remove('hidden');
        el('login-force-box').classList.add('hidden');
        el('login-mask').classList.remove('hidden');
        var le = el('login-err');
        if (errMsg) { le.textContent = errMsg; le.classList.remove('hidden'); }
        else le.classList.add('hidden');
        setTimeout(function () { var p = el('login_pwd'); if (p) p.focus(); }, 50);
    },
    /* 对齐参考 modelChangePassword：登录框整体替换为仅“修改密码 + 修改按钮”的强制视图 */
    openForceChange: function () {
        g_force_pwd_mode = true;
        el('login-normal-box').classList.add('hidden');
        el('login-force-box').classList.remove('hidden');
        el('force_new_pwd').value = '';
        var fe = el('force-pwd-err');
        fe.textContent = '';
        fe.classList.add('hidden');
        el('login-mask').classList.remove('hidden');
        setTimeout(function () { var p = el('force_new_pwd'); if (p) p.focus(); }, 50);
    },
    closeLogin: function () {
        if (g_force_pwd_mode) return;   /* 默认密码未修改前不允许关闭跳过 */
        el('login-mask').classList.add('hidden');
    },
    openPwdModal: function () {
        el('old_pwd').value = ''; el('new_pwd').value = ''; el('new_pwd2').value = '';
        el('pwd-mask').classList.remove('hidden');
    }
};

var Auth = {
    onMainBtn: function () {
        if (g_preview_mode ? Preview.simLogged : !!getToken()) {
            this.logout();
        } else {
            UI.openLogin();
        }
    },
    login: function (btn) {
        var u = el('login_user').value.trim();
        var p = el('login_pwd').value;
        var le = el('login-err');
        if (!p) { le.textContent = '请输入密码'; le.classList.remove('hidden'); return; }
        if (btn && btn.tagName === 'BUTTON') btn.disabled = true;
        apiRequest('POST', '/api/auth/login', { username: u, password: p }).then(function (res) {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            setToken(res.token || '');
            UI.refreshAuthBadge();
            if (res.must_change_password || res.default_password) {
                g_force_old_pwd = p;
                el('login_pwd').value = '';
                UI.openForceChange();
                return;
            }
            UI.closeLogin();
            toast('登录成功');
            MCU.loadPage(g_current_bt, true);
        }).catch(function (err) {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            le.textContent = err.message || '登录失败';
            le.classList.remove('hidden');
        });
    },
    /* 会话仍处默认密码待改状态时（例如刷新页面后调用接口收到 403）重新拉起强制改密视图 */
    enterForceChange: function (oldPwd) {
        g_force_old_pwd = oldPwd || '';
        UI.openForceChange();
    },
    forceChangePassword: function (btn) {
        var n = el('force_new_pwd').value;
        var fe = el('force-pwd-err');
        if (!passwordStrengthOk(n)) {
            window.alert(PWD_FORMAT_MSG);
            return;
        }
        var payload = { new_password: n };
        if (g_force_old_pwd) payload.old_password = g_force_old_pwd;
        if (btn && btn.tagName === 'BUTTON') btn.disabled = true;
        fe.classList.add('hidden');
        apiRequest('POST', '/api/auth/password', payload).then(function () {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            g_force_pwd_mode = false;
            g_force_old_pwd = '';
            el('login-mask').classList.add('hidden');
            el('login-force-box').classList.add('hidden');
            el('login-normal-box').classList.remove('hidden');
            UI.refreshAuthBadge();
            toast('密码修改成功（SUCCESS!）');
            MCU.loadPage(g_current_bt, true);
        }).catch(function (err) {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            fe.textContent = err.message || '修改失败';
            fe.classList.remove('hidden');
        });
    },
    logout: function () {
        var done = function () {
            setToken('');
            g_force_pwd_mode = false;
            g_force_old_pwd = '';
            UI.refreshAuthBadge();
            toast('已退出登录', 'info');
        };
        if (g_preview_mode) { Preview.handle('POST', '/api/auth/logout', {}).then(done); return; }
        apiRequest('POST', '/api/auth/logout', {}).then(done).catch(done);
    },
    changePassword: function (btn) {
        var o = el('old_pwd').value, n1 = el('new_pwd').value, n2 = el('new_pwd2').value;
        if (!passwordStrengthOk(n1)) { window.alert(PWD_FORMAT_MSG); return; }
        if (n1 !== n2) { toast('两次输入的新密码不一致', 'err'); return; }
        if (btn && btn.tagName === 'BUTTON') btn.disabled = true;
        apiRequest('POST', '/api/auth/password', { old_password: o, new_password: n1 }).then(function () {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            el('pwd-mask').classList.add('hidden');
            toast('密码修改成功，下次登录请使用新密码');
        }).catch(function (err) {
            if (btn && btn.tagName === 'BUTTON') btn.disabled = false;
            toast('修改失败：' + err.message, 'err');
        });
    }
};

function refreshTopBadge() {
    if (g_preview_mode) {
        el('net-badge').className = 'badge badge-blue';
        el('net-badge').textContent = '本地预览模式（未连设备）';
        el('ver-badge').textContent = 'SW 预览';
        return;
    }
    if (g_top_poll_busy) return;   /* 上一轮未完成不重叠请求 */
    g_top_poll_busy = true;
    apiRequest('GET', '/api/status').then(function (s) {
        g_top_poll_busy = false;
        var okEth = Number(s.eth_link) === 1, okTcp = Number(s.eth_tcp) === 2;
        var badge = el('net-badge');
        if (okEth && okTcp) { badge.className = 'badge badge-green'; badge.textContent = '有线在线 · ' + (s.ip || ''); }
        else if (okEth) { badge.className = 'badge badge-amber'; badge.textContent = '有线已连接 · 平台未连'; }
        else { badge.className = 'badge badge-red'; badge.textContent = '网线未连接 · 4G CSQ ' + (s.csq || 0); }
        el('ver-badge').textContent = 'SW ' + (s.ver || '--');
    }).catch(function () {
        g_top_poll_busy = false;
        var badge = el('net-badge');
        badge.className = 'badge badge-red';
        badge.textContent = '设备连接中断';
    });
}

function showPreviewBanner(text) {
    el('preview-banner-slot').innerHTML = '<div class="alert alert-info preview-banner">' + esc(text) + '</div>';
}

var g_booted = false;
function bootApp() {
    if (g_booted) return;
    g_booted = true;
    UI.refreshAuthBadge();
    UI.switchTab(MCU_PAGES[0].btntype);
    refreshTopBadge();
    setInterval(function () {
        refreshTopBadge();
        var cfg = POLL_PAGES[g_current_bt];
        if (cfg) MCU.pollLiveOnly(g_current_bt);
    }, 2000);
}

function startWebApp() {
    if (IS_FILE_PREVIEW) {
        showPreviewBanner('当前直接打开的是 HTML 源文件，未连接 ESP32-P4 设备。全部 22 个页签、238 个参数、下拉选项与按钮均可点击预览（参数为参考工程出厂默认值）。点击右上角“登录”（账号 root、任意非空密码）可体验首次默认密码强制修改密码流程；修改 HTML/CSS/JS 后保存并按 Ctrl + F5 即可查看效果。');
        bootApp();
        return;
    }
    /* 非 file:// 场景：先探测设备后端。仅当 HTTP 明确回复但不是本机接口（如静态服务器 404）才进本地预览；
     * 超时/网络无响应说明设备 Web 暂时繁忙，保持在真实模式并每 5 秒自动重连，避免误入预览导致假登录。 */
    var probeTimer = null;
    function probeDeviceBackend() {
        if (probeTimer) { clearTimeout(probeTimer); probeTimer = null; }
        var ctrl = (typeof AbortController !== 'undefined') ? new AbortController() : null;
        var timer = ctrl ? setTimeout(function () { ctrl.abort(); }, 8000) : null;
        fetch('/api/mcu/page?p=systemStatus', { cache: 'no-store', signal: ctrl ? ctrl.signal : undefined })
            .then(function (r) {
                if (timer) clearTimeout(timer);
                return r.json().then(function (d) { return { status: r.status, data: d }; },
                                     function () { return { status: r.status, data: null }; });
            })
            .then(function (res) {
                var d = res.data;
                if (d && d.ok && d.data && d.data.no3 !== undefined) {
                    g_preview_mode = false;
                    el('preview-banner-slot').innerHTML = '';
                    bootApp();
                    refreshTopBadge();
                    MCU.loadPage(g_current_bt, true);
                    return;
                }
                if (res.status === 404 || res.status === 501 || (d && d.ok === false)) {
                    g_preview_mode = true;
                    setToken('');
                    UI.refreshAuthBadge();
                    showPreviewBanner('未探测到设备后端接口（当前打开的可能是静态预览页面而非 http://<设备IP>/），已自动进入本地预览模式：22 个页签、全部参数与按钮均可点击体验。');
                    bootApp();
                    return;
                }
                throw new Error('backend not ready');
            })
            .catch(function () {
                if (timer) clearTimeout(timer);
                g_preview_mode = false;
                if (!g_booted) bootApp();
                showPreviewBanner('设备 Web 服务暂时无响应或响应较慢，正在每 5 秒自动重连（当前仍为真实设备模式，设备恢复后会自动刷新页面）…');
                el('net-badge').className = 'badge badge-red';
                el('net-badge').textContent = '设备 Web 重连中…';
                probeTimer = setTimeout(probeDeviceBackend, 5000);
            });
    }
    probeDeviceBackend();
}

/* 手动输入修改标记（用于 systemSetting.a 同步时间只在用户改动后随保存提交） */
document.addEventListener('input', function (ev) {
    var t = ev.target;
    if (t && t.getAttribute && t.getAttribute('data-key')) t.setAttribute('data-touched', '1');
});

buildShell();

window.addEventListener('DOMContentLoaded', function () { startWebApp(); });
if (document.readyState !== 'loading') startWebApp();
