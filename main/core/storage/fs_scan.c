#include "core/storage/fs_scan.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *ext_of(const char *name)
{
    const char *dot = strrchr(name, '.');
    return (dot && dot != name) ? dot + 1 : "";
}

bool fs_is_audio_name(const char *name)
{
    const char *ext = ext_of(name);
    return strcasecmp(ext, "mp3") == 0 ||
           strcasecmp(ext, "flac") == 0 ||
           strcasecmp(ext, "ogg") == 0 ||
           strcasecmp(ext, "wav") == 0
#if CONFIG_AUDIO_ENABLE_AAC
           || strcasecmp(ext, "m4a") == 0 ||
           strcasecmp(ext, "aac") == 0
#endif
           ;
}

void fs_format_size(uint64_t size, char *buf, size_t len)
{
    if (size >= 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, len, "%.2f GB", (double)size / (1024.0 * 1024.0 * 1024.0));
    } else if (size >= 1024ULL * 1024ULL) {
        snprintf(buf, len, "%.2f MB", (double)size / (1024.0 * 1024.0));
    } else if (size >= 1024ULL) {
        snprintf(buf, len, "%.1f KB", (double)size / 1024.0);
    } else {
        snprintf(buf, len, "%llu B", (unsigned long long)size);
    }
}

static int entry_cmp(const void *a, const void *b)
{
    const fs_entry_t *ea = (const fs_entry_t *)a;
    const fs_entry_t *eb = (const fs_entry_t *)b;
    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }
    return strcasecmp(ea->name, eb->name);
}

int fs_scan_dir(const char *path, fs_entry_t *out, int max, bool audio_only)
{
    if (!path || !out || max <= 0) {
        return -1;
    }

    DIR *dir = opendir(path);
    if (!dir) {
        return -1;
    }

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && count < max) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }

        char full[512];
        snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);

        struct stat st;
        bool is_dir = false;
        uint64_t size = 0;
        if (stat(full, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode);
            size = (uint64_t)st.st_size;
        }

        if (!is_dir && audio_only && !fs_is_audio_name(ent->d_name)) {
            continue;
        }

        fs_entry_t *e = &out[count];
        snprintf(e->name, sizeof(e->name), "%s", ent->d_name);
        e->is_dir = is_dir;
        e->size = size;
        count++;
    }
    closedir(dir);

    qsort(out, count, sizeof(out[0]), entry_cmp);
    return count;
}
