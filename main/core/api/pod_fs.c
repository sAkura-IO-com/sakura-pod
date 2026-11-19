/**
 * @file pod_fs.c
 * @brief 文件系统统一接口实现（VFS/FATFS，零拷贝路径拼接）
 */
#include "core/api/pod_fs.h"

#include "core/hardware/sd_card.h"
#include "core/storage/playlist_store.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"

static const char *TAG = "pod_fs";

struct pod_dir {
    DIR *dir;
};

#define POD_PATH_MAX 320

static void build_path(const char *path, char *buf, size_t len)
{
    if (path == NULL || path[0] == '\0') {
        snprintf(buf, len, "%s", SD_MOUNT_POINT);
    } else if (path[0] == '/') {
        snprintf(buf, len, "%s", path);
    } else {
        snprintf(buf, len, "%s/%s", SD_MOUNT_POINT, path);
    }
}

esp_err_t pod_fs_init(void)
{
    if (sd_card_is_mounted()) {
        return ESP_OK;
    }
    esp_err_t err = sd_card_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
    }
    return err;
}

bool pod_fs_ready(void)
{
    return sd_card_is_mounted();
}

const char *pod_fs_root(void)
{
    return SD_MOUNT_POINT;
}

esp_err_t pod_fs_rescan(void)
{
    if (!sd_card_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }
    return playlist_store_invalidate();
}

pod_dir_t *pod_dir_open(const char *path)
{
    if (!sd_card_is_mounted()) {
        return NULL;
    }
    char full[POD_PATH_MAX];
    build_path(path, full, sizeof(full));
    DIR *dir = opendir(full);
    if (dir == NULL) {
        ESP_LOGW(TAG, "opendir %s failed", full);
        return NULL;
    }
    pod_dir_t *d = calloc(1, sizeof(*d));
    if (d == NULL) {
        closedir(dir);
        return NULL;
    }
    d->dir = dir;
    return d;
}

int pod_dir_read(pod_dir_t *d, pod_file_t *out)
{
    if (d == NULL || d->dir == NULL || out == NULL) {
        return -1;
    }
    struct dirent *ent;
    while ((ent = readdir(d->dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        snprintf(out->name, sizeof(out->name), "%s", ent->d_name);
        out->is_dir = false;
        out->size = 0;
        if (ent->d_type == DT_DIR) {
            out->is_dir = true;
        } else if (ent->d_type == DT_REG) {
            out->is_dir = false;
        }
        return 1;
    }
    return 0;
}

void pod_dir_close(pod_dir_t *d)
{
    if (d == NULL) {
        return;
    }
    if (d->dir != NULL) {
        closedir(d->dir);
    }
    free(d);
}

int pod_fs_list(const char *path, pod_file_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return -1;
    }
    pod_dir_t *d = pod_dir_open(path);
    if (d == NULL) {
        return -1;
    }
    int count = 0;
    while (count < max) {
        if (pod_dir_read(d, &out[count]) != 1) {
            break;
        }
        count++;
    }
    pod_dir_close(d);
    return count;
}
