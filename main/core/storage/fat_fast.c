#include "core/storage/fat_fast.h"

#include <stdlib.h>
#include <string.h>

#include "core/hardware/sd_card.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "fat_fast";

#define FF_MAX_ENTRIES 4096u
#define FF_IO_BUF_SIZE (16u * 1024u)

typedef struct {
    uint32_t clust;
    uint32_t size;
    uint8_t stat; /* exFAT 链状态（0=FAT 链有效, 2=连续），FAT 恒 0 */
    char name[256];
} ff_entry_t;

static struct {
    char dir[512];
    ff_entry_t *entries;
    unsigned count;
    FATFS *fs;
} s_idx;

static SemaphoreHandle_t s_idx_mux;
static portMUX_TYPE s_idx_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void ff_lock(void)
{
    if (s_idx_mux == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_idx_init_mux);
        if (s_idx_mux == NULL) {
            s_idx_mux = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_idx_init_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_idx_mux != NULL) {
        xSemaphoreTake(s_idx_mux, portMAX_DELAY);
    }
}

static void ff_unlock(void)
{
    if (s_idx_mux != NULL) {
        xSemaphoreGive(s_idx_mux);
    }
}

void fat_fast_dir_end(void)
{
    ff_lock();
    free(s_idx.entries);
    s_idx.entries = NULL;
    s_idx.count = 0;
    s_idx.dir[0] = '\0';
    s_idx.fs = NULL;
    ff_unlock();
}

void fat_fast_dir_begin(const char *vfs_dir_path)
{
    fat_fast_dir_end();
    if (vfs_dir_path == NULL) return;
    const size_t mount_len = strlen(SD_MOUNT_POINT);
    if (strncmp(vfs_dir_path, SD_MOUNT_POINT, mount_len) != 0) return;
    const char *fat_path = vfs_dir_path + mount_len;
    if (fat_path[0] == '\0') fat_path = "/";

    FF_DIR dir;
    FRESULT fr = f_opendir(&dir, fat_path);
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "opendir '%s' failed (%d)", fat_path, (int)fr);
        return;
    }
    ff_entry_t *entries = heap_caps_malloc(sizeof(ff_entry_t) * FF_MAX_ENTRIES,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (entries == NULL) {
        f_closedir(&dir);
        return;
    }
    unsigned n = 0;
    FILINFO fno = { 0 };
    while (n < FF_MAX_ENTRIES && f_readdir(&dir, &fno) == FR_OK &&
           fno.fname[0] != '\0') {
        if (fno.fattrib & AM_DIR) continue;
        uint32_t clust;
        uint32_t size;
        uint8_t stat = 0;
#if FF_FS_EXFAT
        if (dir.obj.fs->fs_type == FS_EXFAT) {
            /* f_readdir 刚把整个条目集载入 fs->dirbuf：
               +0 是 0x85 文件项，+32 是 0xC0 流扩展。
               簇号=dirbuf[52]，大小=dirbuf[56]，
               GenFlags bit1(NoFatChain)=连续文件（stat=2）。 */
            const BYTE *db = dir.obj.fs->dirbuf;
            clust = (uint32_t)db[52] | ((uint32_t)db[53] << 8) |
                    ((uint32_t)db[54] << 16) | ((uint32_t)db[55] << 24);
            size = (uint32_t)db[56] | ((uint32_t)db[57] << 8) |
                   ((uint32_t)db[58] << 16) | ((uint32_t)db[59] << 24);
            stat = (db[33] & 2) ? 2 : 0;
        } else
#endif
        {
            /* FAT：f_readdir 返回前 dir_next 只前进一条，
               SFN 在 win[] 的 dptr-32（簇号偏移 20/26）。
               exFAT 分支依赖 fatfs 的 FF_FS_EXFAT=1；IDF 6.1 的 fatfs 默认
               FF_FS_EXFAT=0（FATFS 结构体没有 dirbuf），此时只编 FAT 路径。 */
            const BYTE *sfn =
                dir.obj.fs->win + ((dir.dptr - 32u) % 512u);
            clust = ((uint32_t)(sfn[20] | (sfn[21] << 8)) << 16) |
                    (uint32_t)(sfn[26] | (sfn[27] << 8));
            size = (uint32_t)fno.fsize;
        }
        if (clust < 2) continue;
        entries[n].clust = clust;
        entries[n].size = size;
        entries[n].stat = stat;
        snprintf(entries[n].name, sizeof(entries[n].name), "%s", fno.fname);
        n++;
    }
    FATFS *fs = dir.obj.fs;
    f_closedir(&dir);
    if (n == 0) {
        free(entries);
        return;
    }
    ff_lock();
    snprintf(s_idx.dir, sizeof(s_idx.dir), "%s", vfs_dir_path);
    s_idx.entries = entries;
    s_idx.count = n;
    s_idx.fs = fs;
    ff_unlock();
}

typedef struct {
    FIL fil;
    char *io_buf;
} ff_file_t;

/* ---- funopen 回调：把 FIL 包装成 FILE*，复用现有标签解析器 ---- */

static int ff_read(void *cookie, char *buf, int n)
{
    ff_file_t *file = cookie;
    UINT br = 0;
    FRESULT fr = f_read(&file->fil, buf, (UINT)n, &br);
    if (fr != FR_OK) return -1;
    return (int)br;
}

static fpos_t ff_seek(void *cookie, fpos_t off, int whence)
{
    ff_file_t *file = cookie;
    FIL *f = &file->fil;
    FSIZE_t base;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = f->fptr; break;
    case SEEK_END: base = f->obj.objsize; break;
    default: return -1;
    }
    FSIZE_t target = (off >= 0) ? base + (FSIZE_t)off
                                : base - (FSIZE_t)(-off);
    if (f_lseek(f, target) != FR_OK) return -1;
    return (fpos_t)f->fptr;
}

static int ff_close(void *cookie)
{
    ff_file_t *file = cookie;
    f_close(&file->fil);
    free(file->io_buf);
    free(file);
    return 0;
}

FILE *fat_fast_open(const char *full_path)
{
    if (full_path == NULL) return NULL;
    ff_lock();
    if (s_idx.entries == NULL) {
        ff_unlock();
        return NULL;
    }
    const size_t dlen = strlen(s_idx.dir);
    if (strncmp(full_path, s_idx.dir, dlen) != 0 || full_path[dlen] != '/') {
        ff_unlock();
        return NULL;
    }
    const char *name = full_path + dlen + 1;
    if (strchr(name, '/') != NULL) {
        ff_unlock();
        return NULL;
    }

    ff_entry_t hit = {0};
    bool found = false;
    for (unsigned i = 0; i < s_idx.count; i++) {
        if (strcmp(s_idx.entries[i].name, name) == 0) {
            hit = s_idx.entries[i];
            found = true;
            break;
        }
    }
    FATFS *fs = s_idx.fs;
    ff_unlock();
    if (!found || fs == NULL) return NULL;

    /* FIL 的扇区缓冲会直接进 SDMMC DMA，必须放内部 DMA 可用内存。
       FF_USE_DYN_BUFFERS=1：buf 是动态指针，f_lseek 不会替它分配，
       这里必须预分配（f_close 会释放）。 */
    ff_file_t *file = heap_caps_calloc(1, sizeof(ff_file_t),
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (file == NULL) return NULL;
    FIL *f = &file->fil;
    f->buf = heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                   MALLOC_CAP_CACHE_ALIGNED);
    file->io_buf = heap_caps_malloc(FF_IO_BUF_SIZE, MALLOC_CAP_SPIRAM |
                                    MALLOC_CAP_8BIT | MALLOC_CAP_CACHE_ALIGNED);
    if (f->buf == NULL || file->io_buf == NULL) {
        free(file->io_buf);
        free(f->buf);
        free(file);
        return NULL;
    }
    f->obj.fs = fs;
    f->obj.id = fs->id;
    f->obj.attr = AM_ARC;
    f->obj.sclust = hit.clust;
    f->obj.objsize = hit.size;
    f->obj.stat = hit.stat;
    f->flag = FA_READ;
    FILE *fp = funopen(file, ff_read, NULL, ff_seek, ff_close);
    if (fp == NULL) {
        free(file->io_buf);
        free(f->buf);
        free(file);
        return NULL;
    }
    if (setvbuf(fp, file->io_buf, _IOFBF, FF_IO_BUF_SIZE) != 0) {
        fclose(fp);
        return NULL;
    }
    return fp;
}