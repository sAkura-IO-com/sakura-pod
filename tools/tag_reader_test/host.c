/* tag_reader 真实源码主机回归：Python 生成二进制夹具，这里逐例校验。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/music/tag_reader.h"

static const char *s_dir;
static int s_failures;

static void path_of(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", s_dir, name);
}

static void check(const char *case_name, const char *file,
                  const char *want_title, const char *want_artist)
{
    char path[512];
    path_of(path, sizeof(path), file);
    char title[192] = "x", artist[192] = "x";
    tag_reader_read(path, title, sizeof(title), artist, sizeof(artist));
    if (strcmp(title, want_title) != 0 || strcmp(artist, want_artist) != 0) {
        fprintf(stderr, "FAIL %s: title='%s' (want '%s') artist='%s' (want '%s')\n",
                case_name, title, want_title, artist, want_artist);
        s_failures++;
    } else {
        printf("ok %s\n", case_name);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    s_dir = argv[1];

    check("id3v23_utf8_apic_after", "v23_apic_after.mp3", "标题A", "歌手A");
    check("id3v23_text_after_apic", "v23_text_after_apic.mp3", "标题B", "歌手B");
    check("id3v24_syncsafe", "v24.mp3", "Title C", "Artist C");
    check("id3v22", "v22.mp3", "标题D", "歌手D");
    check("id3v23_utf16le", "v23_utf16.mp3", "标题E", "歌手E");
    check("id3v1_only", "v1.mp3", "Title F", "Artist F");
    check("no_tags", "none.mp3", "", "");
    check("truncated_tag", "trunc.mp3", "", "");
    check("ogg_small", "small.ogg", "OGG标题", "OGG歌手");
    check("ogg_large_20k", "large.ogg", "大注释标题", "大注释歌手");
    check("ogg_truncated", "trunc.ogg", "", "");
    check("flac_plain", "plain.flac", "FLAC标题", "FLAC歌手");
    check("flac_id3_prefix", "id3.flac", "前缀标题", "前缀歌手");

    if (s_failures) {
        fprintf(stderr, "%d case(s) failed\n", s_failures);
        return 1;
    }
    printf("all tag_reader cases passed\n");
    return 0;
}