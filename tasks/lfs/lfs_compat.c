/*
*********************************************************************************************************
*    模块名称: LittleFS 到 FATFS(VFS/POSIX) 兼容层实现
*    说明: 挂载 flash 分区 "logs"(label) 到 "/logs"，并把 "/log/..." 映射到 "/logs/log/..."。
*    修改记录 :
*        V1.0    2026-12-26   --       新增 LittleFS API 到 FATFS/VFS POSIX 接口映射层，挂载 /logs
*        V1.1   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*********************************************************************************************************
*/
#include "main.h"
#include "esp_vfs_fat.h"

static const char *TAG_LFS = "lfs_compat";
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static int s_mounted = 0;

lfs_t g_lfs_t = {0};

#define LFS_FILE_MAGIC  0x4C46504FU
#define LFS_DIR_MAGIC   0x4C444952U

/*******************************************************************************************************
*    函 数 名: lfs_errno_to_err
*    功能说明: lfs_errno_to_err（业务接口实现）
*    形    参: e
*    返 回 值: static int
*******************************************************************************************************/
static int lfs_errno_to_err(int e)
{
    switch (e) {
        case ENOENT: return LFS_ERR_NOENT;
        case EEXIST: return LFS_ERR_EXIST;
        case ENOTDIR: return LFS_ERR_NOTDIR;
        case EISDIR: return LFS_ERR_ISDIR;
        case ENOTEMPTY: return LFS_ERR_NOTEMPTY;
        case EBADF: return LFS_ERR_BADF;
        case EINVAL: return LFS_ERR_INVAL;
        case ENOSPC: return LFS_ERR_NOSPC;
        case ENAMETOOLONG: return LFS_ERR_NAMETOOLONG;
        default: return LFS_ERR_IO;
    }
}

/*******************************************************************************************************
*    函 数 名: lfs_map_path
*    功能说明: lfs_map_path（业务接口实现）
*    形    参: in、out、out_size
*    返 回 值: static int
*******************************************************************************************************/
static int lfs_map_path(const char *in, char *out, size_t out_size)
{
    if (in == NULL || out == NULL || out_size == 0) return LFS_ERR_INVAL;
    if (strncmp(in, "/logs", 5) == 0) {
        if (strlen(in) >= out_size) return LFS_ERR_NAMETOOLONG;
        strcpy(out, in);
        return 0;
    }
    if (in[0] == '/') {
        int n = snprintf(out, out_size, "/logs%s", in);
        if (n < 0 || (size_t)n >= out_size) return LFS_ERR_NAMETOOLONG;
        return 0;
    }
    return LFS_ERR_INVAL;
}

/*******************************************************************************************************
*    函 数 名: lfs_compat_mount
*    功能说明: lfs_compat_mount（业务接口实现）
*    形    参: 无
*    返 回 值: int
*******************************************************************************************************/
int lfs_compat_mount(void)
{
    if (s_mounted) return LFS_ERR_OK;

    esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = true,
        .max_files = 8,
        .allocation_unit_size = 4096,
    };
    esp_err_t ret = esp_vfs_fat_spiflash_mount_rw_wl("/logs", "logs", &cfg, &s_wl_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_LFS, "FATFS mount /logs failed: %s", esp_err_to_name(ret));
        return LFS_ERR_IO;
    }
    s_mounted = 1;
    (void)mkdir("/logs/log", 0777);
    (void)mkdir("/logs/log/current", 0777);
    (void)mkdir("/logs/log/pending", 0777);
    ESP_LOGI(TAG_LFS, "FATFS mounted at /logs (partition label logs)");
    return LFS_ERR_OK;
}

/*******************************************************************************************************
*    函 数 名: lfs_fill_info_from_stat
*    功能说明: lfs_fill_info_from_stat（业务接口实现）
*    形    参: st、info
*    返 回 值: static int
*******************************************************************************************************/
static int lfs_fill_info_from_stat(const struct stat *st, struct lfs_info *info)
{
    if (st == NULL || info == NULL) return LFS_ERR_INVAL;
    memset(info, 0, sizeof(*info));
    info->type = S_ISDIR(st->st_mode) ? LFS_TYPE_DIR : LFS_TYPE_REG;
    info->size = (lfs_off_t)st->st_size;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_stat
*    功能说明: lfs_stat（业务接口实现）
*    形    参: lfs、path、info
*    返 回 值: int
*******************************************************************************************************/
int lfs_stat(lfs_t *lfs, const char *path, struct lfs_info *info)
{
    (void)lfs;
    char full[192];
    struct stat st;
    if (info == NULL) return LFS_ERR_INVAL;
    int rc = lfs_map_path(path, full, sizeof(full));
    if (rc != 0) return rc;
    if (stat(full, &st) != 0) return lfs_errno_to_err(errno);
    lfs_fill_info_from_stat(&st, info);
    const char *base = strrchr(full, '/');
    snprintf(info->name, sizeof(info->name), "%s", base ? base + 1 : full);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_mkdir
*    功能说明: lfs_mkdir（业务接口实现）
*    形    参: lfs、path
*    返 回 值: int
*******************************************************************************************************/
int lfs_mkdir(lfs_t *lfs, const char *path)
{
    (void)lfs;
    char full[192];
    int rc = lfs_map_path(path, full, sizeof(full));
    if (rc != 0) return rc;
    if (mkdir(full, 0777) != 0) return lfs_errno_to_err(errno);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_remove
*    功能说明: lfs_remove（业务接口实现）
*    形    参: lfs、path
*    返 回 值: int
*******************************************************************************************************/
int lfs_remove(lfs_t *lfs, const char *path)
{
    (void)lfs;
    char full[192];
    int rc = lfs_map_path(path, full, sizeof(full));
    if (rc != 0) return rc;
    if (remove(full) != 0) return lfs_errno_to_err(errno);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_rename
*    功能说明: lfs_rename（业务接口实现）
*    形    参: lfs、oldpath、newpath
*    返 回 值: int
*******************************************************************************************************/
int lfs_rename(lfs_t *lfs, const char *oldpath, const char *newpath)
{
    (void)lfs;
    char oldfull[192], newfull[192];
    int rc = lfs_map_path(oldpath, oldfull, sizeof(oldfull));
    if (rc != 0) return rc;
    rc = lfs_map_path(newpath, newfull, sizeof(newfull));
    if (rc != 0) return rc;
    if (rename(oldfull, newfull) != 0) return lfs_errno_to_err(errno);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_dir_open
*    功能说明: lfs_dir_open（业务接口实现）
*    形    参: lfs、dir、path
*    返 回 值: int
*******************************************************************************************************/
int lfs_dir_open(lfs_t *lfs, lfs_dir_t *dir, const char *path)
{
    (void)lfs;
    char full[192];
    if (dir == NULL) return LFS_ERR_INVAL;
    int rc = lfs_map_path(path, full, sizeof(full));
    if (rc != 0) return rc;
    DIR *d = opendir(full);
    if (d == NULL) return lfs_errno_to_err(errno);
    memset(dir, 0, sizeof(*dir));
    dir->dir = d;
    dir->magic = LFS_DIR_MAGIC;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_dir_close
*    功能说明: lfs_dir_close（业务接口实现）
*    形    参: lfs、dir
*    返 回 值: int
*******************************************************************************************************/
int lfs_dir_close(lfs_t *lfs, lfs_dir_t *dir)
{
    (void)lfs;
    if (dir == NULL || dir->magic != LFS_DIR_MAGIC || dir->dir == NULL) return LFS_ERR_INVAL;
    closedir(dir->dir);
    memset(dir, 0, sizeof(*dir));
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_dir_read
*    功能说明: lfs_dir_read（业务接口实现）
*    形    参: lfs、dir、info
*    返 回 值: int
*******************************************************************************************************/
int lfs_dir_read(lfs_t *lfs, lfs_dir_t *dir, struct lfs_info *info)
{
    (void)lfs;
    if (dir == NULL || dir->magic != LFS_DIR_MAGIC || dir->dir == NULL || info == NULL) return LFS_ERR_INVAL;
    struct dirent *ent;
    errno = 0;
    ent = readdir(dir->dir);
    if (ent == NULL) {
        return (errno != 0) ? lfs_errno_to_err(errno) : 0;
    }
    memset(info, 0, sizeof(*info));
    snprintf(info->name, sizeof(info->name), "%s", ent->d_name);
    info->type = (ent->d_type == DT_DIR) ? LFS_TYPE_DIR : LFS_TYPE_REG;
    info->size = 0;
    return 1;
}

/*******************************************************************************************************
*    函 数 名: lfs_file_open
*    功能说明: lfs_file_open（业务接口实现）
*    形    参: lfs、file、path、flags
*    返 回 值: int
*******************************************************************************************************/
int lfs_file_open(lfs_t *lfs, lfs_file_t *file, const char *path, int flags)
{
    (void)lfs;
    char full[192];
    int oflags = 0;
    if (file == NULL) return LFS_ERR_INVAL;
    int rc = lfs_map_path(path, full, sizeof(full));
    if (rc != 0) return rc;

    switch (flags & 0x03) {
        case LFS_O_WRONLY: oflags = O_WRONLY; break;
        case LFS_O_RDWR:   oflags = O_RDWR;   break;
        case LFS_O_RDONLY:
        default:           oflags = O_RDONLY; break;
    }
    if (flags & LFS_O_CREAT)  oflags |= O_CREAT;
    if (flags & LFS_O_TRUNC)  oflags |= O_TRUNC;
    if (flags & LFS_O_APPEND) oflags |= O_APPEND;
    if (flags & LFS_O_EXCL)   oflags |= O_EXCL;

    int fd = open(full, oflags, 0666);
    if (fd < 0) return lfs_errno_to_err(errno);
    file->fd = fd;
    file->magic = LFS_FILE_MAGIC;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: lfs_file_close
*    功能说明: lfs_file_close（业务接口实现）
*    形    参: lfs、file
*    返 回 值: int
*******************************************************************************************************/
int lfs_file_close(lfs_t *lfs, lfs_file_t *file)
{
    (void)lfs;
    if (file == NULL || file->magic != LFS_FILE_MAGIC) return LFS_ERR_INVAL;
    int ret = close(file->fd);
    file->fd = -1;
    file->magic = 0;
    return (ret == 0) ? 0 : lfs_errno_to_err(errno);
}

/*******************************************************************************************************
*    函 数 名: lfs_file_read
*    功能说明: lfs_file_read（业务接口实现）
*    形    参: lfs、file、buffer、size
*    返 回 值: lfs_ssize_t
*******************************************************************************************************/
lfs_ssize_t lfs_file_read(lfs_t *lfs, lfs_file_t *file, void *buffer, uint32_t size)
{
    (void)lfs;
    if (file == NULL || file->magic != LFS_FILE_MAGIC || buffer == NULL) return LFS_ERR_INVAL;
    ssize_t n = read(file->fd, buffer, size);
    if (n < 0) return lfs_errno_to_err(errno);
    return (lfs_ssize_t)n;
}

/*******************************************************************************************************
*    函 数 名: lfs_file_write
*    功能说明: lfs_file_write（业务接口实现）
*    形    参: lfs、file、buffer、size
*    返 回 值: lfs_ssize_t
*******************************************************************************************************/
lfs_ssize_t lfs_file_write(lfs_t *lfs, lfs_file_t *file, const void *buffer, uint32_t size)
{
    (void)lfs;
    if (file == NULL || file->magic != LFS_FILE_MAGIC || buffer == NULL) return LFS_ERR_INVAL;
    uint32_t written = 0;
    const uint8_t *p = (const uint8_t *)buffer;
    while (written < size) {
        ssize_t n = write(file->fd, p + written, size - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return lfs_errno_to_err(errno);
        }
        if (n == 0) break;
        written += (uint32_t)n;
    }
    return (lfs_ssize_t)written;
}

/*******************************************************************************************************
*    函 数 名: lfs_file_seek
*    功能说明: lfs_file_seek（业务接口实现）
*    形    参: lfs、file、off、whence
*    返 回 值: lfs_soff_t
*******************************************************************************************************/
lfs_soff_t lfs_file_seek(lfs_t *lfs, lfs_file_t *file, lfs_soff_t off, int whence)
{
    (void)lfs;
    if (file == NULL || file->magic != LFS_FILE_MAGIC) return LFS_ERR_INVAL;
    off_t pos = lseek(file->fd, (off_t)off, whence);
    if (pos < 0) return lfs_errno_to_err(errno);
    return (lfs_soff_t)pos;
}

/*******************************************************************************************************
*    函 数 名: lfs_file_truncate
*    功能说明: lfs_file_truncate（业务接口实现）
*    形    参: lfs、file、length
*    返 回 值: int
*******************************************************************************************************/
int lfs_file_truncate(lfs_t *lfs, lfs_file_t *file, lfs_off_t length)
{
    (void)lfs;
    if (file == NULL || file->magic != LFS_FILE_MAGIC || length < 0) return LFS_ERR_INVAL;
    if (ftruncate(file->fd, (off_t)length) != 0) return lfs_errno_to_err(errno);
    return 0;
}
/******************************************  (END OF FILE) **********************************************/
