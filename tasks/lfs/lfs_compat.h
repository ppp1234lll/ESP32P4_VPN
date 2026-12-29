/*
*********************************************************************************************************
*    模块名称: LittleFS API 到 POSIX/VFS(FATFS) 的兼容层
*    说明: log.c 沿用参考 LittleFS 调用方式，底层映射到挂载于 /logs 的 FATFS 分区文件。
*          路径映射："/log/..." -> "/logs/log/..."
*    修改记录 :
*        V1.0    2026-12-26   --       LittleFS 到 FATFS(/logs) 兼容层接口声明
*********************************************************************************************************
*/
#ifndef LFS_COMPAT_H
#define LFS_COMPAT_H

#include <stdint.h>
#include <stdio.h>
#include <dirent.h>

#define LFS_ERR_OK       0
#define LFS_ERR_IO      (-5)
#define LFS_ERR_NOENT   (-2)
#define LFS_ERR_EXIST   (-17)
#define LFS_ERR_NOTDIR  (-20)
#define LFS_ERR_ISDIR   (-21)
#define LFS_ERR_NOTEMPTY (-39)
#define LFS_ERR_BADF    (-9)
#define LFS_ERR_INVAL   (-22)
#define LFS_ERR_NOSPC   (-28)
#define LFS_ERR_NAMETOOLONG (-36)

#define LFS_TYPE_REG     1
#define LFS_TYPE_DIR     2

#define LFS_O_RDONLY     0x01
#define LFS_O_WRONLY     0x02
#define LFS_O_RDWR       0x03
#define LFS_O_CREAT      0x40
#define LFS_O_EXCL       0x80
#define LFS_O_TRUNC      0x200
#define LFS_O_APPEND     0x400

#define LFS_SEEK_SET     SEEK_SET
#define LFS_SEEK_CUR     SEEK_CUR
#define LFS_SEEK_END     SEEK_END

typedef int32_t lfs_off_t;
typedef int32_t lfs_soff_t;
typedef int32_t lfs_ssize_t;

typedef struct { int dummy; } lfs_t;
extern lfs_t g_lfs_t;

typedef struct {
    int fd;
    uint32_t magic;
} lfs_file_t;

typedef struct {
    DIR *dir;
    uint32_t magic;
} lfs_dir_t;

struct lfs_info {
    uint8_t type;
    char name[256];
    lfs_off_t size;
};

int lfs_compat_mount(void);
int lfs_stat(lfs_t *lfs, const char *path, struct lfs_info *info);
int lfs_mkdir(lfs_t *lfs, const char *path);
int lfs_remove(lfs_t *lfs, const char *path);
int lfs_rename(lfs_t *lfs, const char *oldpath, const char *newpath);
int lfs_dir_open(lfs_t *lfs, lfs_dir_t *dir, const char *path);
int lfs_dir_close(lfs_t *lfs, lfs_dir_t *dir);
int lfs_dir_read(lfs_t *lfs, lfs_dir_t *dir, struct lfs_info *info);
int lfs_file_open(lfs_t *lfs, lfs_file_t *file, const char *path, int flags);
int lfs_file_close(lfs_t *lfs, lfs_file_t *file);
lfs_ssize_t lfs_file_read(lfs_t *lfs, lfs_file_t *file, void *buffer, uint32_t size);
lfs_ssize_t lfs_file_write(lfs_t *lfs, lfs_file_t *file, const void *buffer, uint32_t size);
lfs_soff_t lfs_file_seek(lfs_t *lfs, lfs_file_t *file, lfs_soff_t off, int whence);
int lfs_file_truncate(lfs_t *lfs, lfs_file_t *file, lfs_off_t length);

#endif /* LFS_COMPAT_H */
/******************************************  (END OF FILE) **********************************************/
