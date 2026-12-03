/**
 * @file novel_cache.c
 * @brief 文件缓存 + PSRAM 内存缓存（SD 写失败时仍能在本次运行内复用）。
 */
#include "novel_cache.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"

#include "novel_log.h"

static const char *TAG = "novel_cache";

static char s_root[160];

/* ---------------- PSRAM 内存缓存（最多 3MB / 64 项） ---------------- */
#define MEM_MAX_ENTRIES 64
#define MEM_MAX_BYTES (3 * 1024 * 1024)

typedef struct {
    char rel[96];
    void *data;
    size_t len;
    uint32_t age;
} mem_entry_t;

static mem_entry_t s_mem[MEM_MAX_ENTRIES];
static size_t s_mem_bytes;
static uint32_t s_mem_age;
static SemaphoreHandle_t s_lock;

static void mem_lock(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static void mem_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void *mem_dup(const void *data, size_t len)
{
    void *p = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (p == NULL) {
        p = malloc(len);
    }
    if (p != NULL) {
        memcpy(p, data, len);
    }
    return p;
}

static bool mem_get(const char *rel, void **out, size_t *len)
{
    bool found = false;
    mem_lock();
    for (int i = 0; i < MEM_MAX_ENTRIES; i++) {
        if (s_mem[i].data != NULL && strcmp(s_mem[i].rel, rel) == 0) {
            void *dup = mem_dup(s_mem[i].data, s_mem[i].len);
            if (dup != NULL) {
                *out = dup;
                if (len != NULL) {
                    *len = s_mem[i].len;
                }
                s_mem[i].age = ++s_mem_age;
                found = true;
            }
            break;
        }
    }
    mem_unlock();
    return found;
}

static void mem_put(const char *rel, const void *data, size_t len)
{
    if (len == 0 || len > MEM_MAX_BYTES) {
        return;
    }
    mem_lock();
    int slot = -1;
    for (int i = 0; i < MEM_MAX_ENTRIES; i++) {
        if (s_mem[i].data != NULL && strcmp(s_mem[i].rel, rel) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < MEM_MAX_ENTRIES; i++) {
            if (s_mem[i].data == NULL) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        /* 简单淘汰最旧一项 */
        uint32_t oldest = 0xFFFFFFFF;
        for (int i = 0; i < MEM_MAX_ENTRIES; i++) {
            if (s_mem[i].age < oldest) {
                oldest = s_mem[i].age;
                slot = i;
            }
        }
    }
    if (slot >= 0) {
        if (s_mem[slot].data != NULL) {
            s_mem_bytes -= s_mem[slot].len;
            free(s_mem[slot].data);
        }
        void *dup = mem_dup(data, len);
        if (dup != NULL) {
            snprintf(s_mem[slot].rel, sizeof(s_mem[slot].rel), "%s", rel);
            s_mem[slot].data = dup;
            s_mem[slot].len = len;
            s_mem[slot].age = ++s_mem_age;
            s_mem_bytes += len;
            while (s_mem_bytes > MEM_MAX_BYTES) {
                uint32_t oldest2 = 0xFFFFFFFF;
                int victim = -1;
                for (int i = 0; i < MEM_MAX_ENTRIES; i++) {
                    if (s_mem[i].data != NULL && s_mem[i].age < oldest2) {
                        oldest2 = s_mem[i].age;
                        victim = i;
                    }
                }
                if (victim < 0) {
                    break;
                }
                s_mem_bytes -= s_mem[victim].len;
                free(s_mem[victim].data);
                s_mem[victim].data = NULL;
                s_mem[victim].len = 0;
            }
        }
    }
    mem_unlock();
}

/* ---------------- 文件缓存 ---------------- */

void novel_cache_set_root(const char *root)
{
    if (root == NULL) {
        s_root[0] = '\0';
        return;
    }
    snprintf(s_root, sizeof(s_root), "%s", root);
    struct statvfs vfs;
    if (statvfs(root, &vfs) == 0) {
        NOVEL_LOGI(TAG, "cache root=%s free=%lluKB", root,
                   (unsigned long long)((uint64_t)vfs.f_bavail * vfs.f_frsize / 1024));
    } else {
        NOVEL_LOGW(TAG, "cache root=%s statvfs failed errno=%d", root, errno);
    }
}

const char *novel_cache_root(void)
{
    return s_root[0] ? s_root : NULL;
}

char *novel_id_hex(const char *a, const char *b)
{
    uint64_t h = 1469598103934665603ULL;
    const char *parts[2] = {a != NULL ? a : "", b != NULL ? b : ""};
    for (int k = 0; k < 2; k++) {
        for (const unsigned char *p = (const unsigned char *)parts[k]; *p; p++) {
            h ^= (uint64_t)(*p);
            h *= 1099511628211ULL;
        }
        h ^= 0x1f;
        h *= 1099511628211ULL;
    }
    char *out = (char *)malloc(17);
    if (out != NULL) {
        snprintf(out, 17, "%016llx", (unsigned long long)h);
    }
    return out;
}

static int mkdirs(const char *path)
{
    char tmp[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
                /* ignore, fopen decides */
            }
            tmp[i] = '/';
        }
    }
    return 0;
}

char *novel_cache_full(const char *rel)
{
    if (s_root[0] == '\0' || rel == NULL) {
        return NULL;
    }
    size_t n = strlen(s_root) + 1 + strlen(rel) + 1;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        snprintf(p, n, "%s/%s", s_root, rel);
    }
    return p;
}

bool novel_cache_exists(const char *rel)
{
    char *full = novel_cache_full(rel);
    if (full == NULL) {
        return false;
    }
    struct stat st;
    bool ok = (stat(full, &st) == 0 && st.st_size > 0);
    free(full);
    return ok;
}

int novel_cache_write(const char *rel, const void *data, size_t len)
{
    /* 无论 SD 是否可写，都先放内存缓存 */
    mem_put(rel, data, len);

    char *full = novel_cache_full(rel);
    if (full == NULL) {
        return -1;
    }
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", full);
    char *slash = strrchr(parent, '/');
    if (slash != NULL) {
        *slash = '\0';
        mkdirs(parent);
    }
    FILE *f = fopen(full, "wb");
    if (f == NULL) {
        NOVEL_LOGW(TAG, "cache fopen failed rel=%s errno=%d root=%s", rel, errno,
                   s_root);
        free(full);
        return -1;
    }
    size_t wr = fwrite(data, 1, len, f);
    fclose(f);
    free(full);
    if (wr != len) {
        NOVEL_LOGW(TAG, "cache fwrite short rel=%s %u/%u", rel, (unsigned)wr,
                   (unsigned)len);
        return -1;
    }
    return 0;
}

int novel_cache_read(const char *rel, void **out, size_t *len)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (len != NULL) {
        *len = 0;
    }
    if (rel == NULL || out == NULL) {
        return -1;
    }
    size_t mlen = 0;
    if (mem_get(rel, out, &mlen)) {
        if (len != NULL) {
            *len = mlen;
        }
        return 0;
    }

    char *full = novel_cache_full(rel);
    if (full == NULL) {
        return -1;
    }
    FILE *f = fopen(full, "rb");
    free(full);
    if (f == NULL) {
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return -1;
    }
    fseek(f, 0, SEEK_SET);
    void *buf = heap_caps_malloc((size_t)sz + 1, MALLOC_CAP_SPIRAM);
    if (buf == NULL) {
        buf = malloc((size_t)sz + 1);
    }
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    ((char *)buf)[rd] = '\0';
    *out = buf;
    if (len != NULL) {
        *len = rd;
    }
    /* 回填内存缓存，后续同次运行直接命中 */
    mem_put(rel, buf, rd);
    return 0;
}
