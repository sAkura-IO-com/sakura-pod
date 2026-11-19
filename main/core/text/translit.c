#include "core/text/translit.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "core/text/translit_han_data.h"

/* Hiragana 3041..3096 / Katakana 30A1..30F6：只取罗马字首字母 */
static const char kana_letters[] =
    "aaiiuueeookgkgkgkgkgszszszszsztdtdttdtdtdnnnnnhbphbpfbphbphbpmmmmmyyyyyyrrrrrwwwwwnvkk";

/* 常见韩国姓氏：按 Revised Romanization 首字母（김 Kim→K、박 Park→P…） */
static const struct {
    const char *syl;
    char letter;
} korean_surname[] = {
    { "김", 'K' }, { "박", 'P' }, { "이", 'L' }, { "최", 'C' }, { "정", 'J' },
    { "강", 'G' }, { "조", 'J' }, { "윤", 'Y' }, { "장", 'J' }, { "임", 'L' },
    { "한", 'H' }, { "오", 'O' }, { "서", 'S' }, { "신", 'S' }, { "권", 'G' },
    { "황", 'H' }, { "안", 'A' }, { "송", 'S' }, { "전", 'J' }, { "홍", 'H' },
    { "유", 'Y' }, { "고", 'G' }, { "문", 'M' }, { "양", 'Y' }, { "손", 'S' },
    { "배", 'B' }, { "백", 'B' }, { "허", 'H' }, { "남", 'N' }, { "심", 'S' },
    { "노", 'N' }, { "하", 'H' }, { "곽", 'G' }, { "성", 'S' }, { "차", 'C' },
    { "주", 'J' }, { "우", 'W' }, { "구", 'G' }, { "민", 'M' }, { "진", 'J' },
    { "나", 'N' }, { "지", 'J' }, { "엄", 'E' }, { "채", 'C' }, { "원", 'W' },
    { "천", 'C' }, { "방", 'B' }, { "공", 'G' }, { "현", 'H' }, { "함", 'H' },
    { "변", 'B' }, { "염", 'Y' }, { "여", 'Y' }, { "추", 'C' }, { "도", 'D' },
};

static int table_letter(const uint32_t *cps, const uint8_t *letters,
                        uint32_t count, uint32_t cp)
{
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (cps[mid] < cp) lo = mid + 1;
        else hi = mid;
    }
    if (lo < count && cps[lo] == cp) return letters[lo];
    return -1;
}

static int han_cn_letter(uint32_t cp)
{
    return table_letter(translit_cn_cps, translit_cn_letters,
                        translit_cn_count, cp);
}

static int han_jp_letter(uint32_t cp)
{
    return table_letter(translit_jp_cps, translit_jp_letters,
                        translit_jp_count, cp);
}

/* 中文多音字姓氏覆盖（只作用于标题首字） */
static const struct { const char *ch; char letter; } cn_surname[] = {
    { "单", 'S' }, { "仇", 'Q' }, { "解", 'X' }, { "查", 'Z' },
    { "区", 'O' }, { "曾", 'Z' }, { "朴", 'P' }, { "尉", 'Y' },
    { "乐", 'Y' }, { "覃", 'Q' }, { "缪", 'M' }, { "秘", 'B' },
    { "繁", 'P' }, { "员", 'Y' }, { "藏", 'Z' }, { "盖", 'G' },
    { "折", 'S' }, { "都", 'D' }, { "阚", 'K' }, { "訾", 'Z' },
    { "句", 'G' }, { "过", 'G' }, { "华", 'H' }, { "任", 'R' },
    { "燕", 'Y' }, { "纪", 'J' }, { "长", 'C' },
};

/* 日文常见地名（汉字-only 标题也能归到日文读音） */
static const struct { const char *name; char letter; } jp_place[] = {
    { "東京", 'T' }, { "大阪", 'O' }, { "京都", 'K' }, { "北海道", 'H' },
    { "名古屋", 'N' }, { "横浜", 'Y' }, { "神戸", 'K' }, { "福岡", 'F' },
    { "札幌", 'S' }, { "仙台", 'S' }, { "広島", 'H' }, { "長崎", 'N' },
    { "沖縄", 'O' }, { "奈良", 'N' }, { "和歌山", 'W' }, { "千葉", 'C' },
    { "埼玉", 'S' }, { "群馬", 'G' }, { "栃木", 'T' }, { "茨城", 'I' },
    { "山梨", 'Y' }, { "静岡", 'S' }, { "愛知", 'A' }, { "岐阜", 'G' },
    { "三重", 'M' }, { "滋賀", 'S' }, { "兵庫", 'H' }, { "鳥取", 'T' },
    { "島根", 'S' }, { "岡山", 'O' }, { "山口", 'Y' }, { "徳島", 'T' },
    { "香川", 'K' }, { "愛媛", 'E' }, { "高知", 'K' }, { "佐賀", 'S' },
    { "熊本", 'K' }, { "大分", 'O' }, { "宮崎", 'M' }, { "鹿児島", 'K' },
};

/* 日文常见姓氏整体覆盖（避免 小/藤 等姓名读音与普通词冲突） */
static const struct { const char *name; char letter; } jp_surname[] = {
    { "小林", 'K' }, { "小野", 'O' }, { "小川", 'O' }, { "小島", 'K' },
    { "小山", 'K' }, { "小泉", 'K' }, { "小松", 'K' }, { "小池", 'K' },
    { "小沢", 'O' }, { "藤原", 'F' }, { "藤田", 'F' }, { "藤井", 'F' },
    { "藤本", 'F' }, { "佐藤", 'S' }, { "鈴木", 'S' }, { "高橋", 'T' },
    { "田中", 'T' }, { "渡辺", 'W' }, { "伊藤", 'I' }, { "山本", 'Y' },
    { "中村", 'N' }, { "加藤", 'K' }, { "吉田", 'Y' }, { "山田", 'Y' },
    { "佐々木", 'S' }, { "山口", 'Y' }, { "松本", 'M' }, { "井上", 'I' },
    { "木村", 'K' }, { "斎藤", 'S' }, { "清水", 'S' }, { "山崎", 'Y' },
    { "森", 'M' }, { "池田", 'I' }, { "橋本", 'H' }, { "阿部", 'A' },
    { "石川", 'I' }, { "山下", 'Y' }, { "中島", 'N' }, { "石井", 'I' },
    { "前田", 'M' }, { "岡田", 'O' }, { "後藤", 'G' }, { "長谷川", 'H' },
    { "村上", 'M' }, { "近藤", 'K' }, { "石田", 'I' }, { "遠藤", 'E' },
    { "青木", 'A' }, { "坂本", 'S' }, { "福田", 'F' }, { "太田", 'O' },
    { "西村", 'N' }, { "金子", 'K' }, { "岡本", 'O' }, { "中野", 'N' },
    { "三浦", 'M' }, { "原田", 'H' }, { "中川", 'N' }, { "松田", 'M' },
    { "竹内", 'T' }, { "田村", 'T' }, { "中山", 'N' }, { "和田", 'W' },
    { "石原", 'I' }, { "森田", 'M' }, { "上田", 'U' }, { "内田", 'U' },
    { "柴田", 'S' }, { "酒井", 'S' }, { "宮崎", 'M' }, { "横山", 'Y' },
    { "高木", 'T' }, { "安藤", 'A' }, { "宮本", 'M' }, { "大野", 'O' },
    { "高田", 'T' }, { "小島", 'K' }, { "谷口", 'T' }, { "今井", 'I' },
    { "工藤", 'K' }, { "武田", 'T' }, { "尾崎", 'O' }, { "上野", 'U' },
    { "杉山", 'S' }, { "増田", 'M' }, { "小山", 'K' }, { "平野", 'H' },
    { "大塚", 'O' }, { "千葉", 'C' }, { "久保", 'K' }, { "松井", 'M' },
    { "岩崎", 'I' }, { "桜井", 'S' }, { "木下", 'K' }, { "野口", 'N' },
    { "松尾", 'M' }, { "野村", 'N' }, { "菊地", 'K' }, { "佐野", 'S' },
    { "杉本", 'S' }, { "大西", 'O' }, { "古川", 'F' }, { "浜田", 'H' },
    { "市川", 'I' }, { "高野", 'T' }, { "水野", 'M' }, { "吉川", 'Y' },
    { "山内", 'Y' }, { "西田", 'N' }, { "西川", 'N' }, { "菊池", 'K' },
    { "北村", 'K' }, { "福島", 'F' }, { "安田", 'Y' }, { "中田", 'N' },
};

static uint32_t utf8_decode(const char *s, size_t *len)
{
    const uint8_t *p = (const uint8_t *)s;
    uint32_t cp = 0;
    size_t n = 1;
    if (p[0] < 0x80) {
        cp = p[0];
    } else if ((p[0] & 0xE0) == 0xC0 && p[1] != 0) {
        cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        n = 2;
    } else if ((p[0] & 0xF0) == 0xE0 && p[1] != 0 && p[2] != 0) {
        cp = ((uint32_t)(p[0] & 0x0F) << 12) |
             ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        n = 3;
    } else if ((p[0] & 0xF8) == 0xF0 && p[1] != 0 && p[2] != 0 && p[3] != 0) {
        cp = ((uint32_t)(p[0] & 0x07) << 18) |
             ((uint32_t)(p[1] & 0x3F) << 12) |
             ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        n = 4;
    } else {
        cp = 0xFFFD;
    }
    if (len != NULL) *len = n;
    return cp;
}

static bool is_kana(uint32_t cp)
{
    return (cp >= 0x3041 && cp <= 0x3096) ||
           (cp >= 0x30A1 && cp <= 0x30F6);
}

static bool title_has_kana(const char *s)
{
    if (s == NULL) return false;
    for (const char *p = s; *p != '\0';) {
        size_t n = 0;
        uint32_t cp = utf8_decode(p, &n);
        if (is_kana(cp)) return true;
        p += n;
    }
    return false;
}

static int kana_letter(uint32_t cp)
{
    char c = 0;
    if (cp >= 0x3041 && cp <= 0x3096) {
        c = kana_letters[cp - 0x3041];
    } else if (cp >= 0x30A1 && cp <= 0x30F6) {
        c = kana_letters[cp - 0x30A1];
    }
    if (c == 0) return TRANSLIT_OTHER;
    return toupper((unsigned char)c) - 'A';
}

static int hangul_letter(uint32_t cp)
{
    if (cp < 0xAC00 || cp > 0xD7A3) return TRANSLIT_OTHER;
    const int idx = (int)(cp - 0xAC00);
    const int ini = idx / 588;
    const int vow = (idx % 588) / 28;
    static const char ini_letter[19] = {
        'G', 'K', 'N', 'D', 'D', 'R', 'M', 'B', 'B', 'S',
        'S', 0,   'J', 'J', 'C', 'K', 'T', 'P', 'H',
    };
    if (ini == 11) {   /* ㅇ：首字母取元音 */
        if (vow <= 4) return 'A' - 'A';
        if (vow <= 9) return 'E' - 'A';
        if (vow <= 14) return 'O' - 'A';
        if (vow <= 19) return 'U' - 'A';
        if (vow == 20) return 'E' - 'A';
        return 'I' - 'A';
    }
    char c = ini_letter[ini];
    return (c != 0) ? (c - 'A') : TRANSLIT_OTHER;
}

static bool is_ignored_punct(uint32_t cp)
{
    if (cp < 0x80) {
        return isspace((int)cp) || ispunct((int)cp);
    }
    return (cp >= 0x3000 && cp <= 0x303F) ||   /* CJK punct */
           (cp >= 0xFF01 && cp <= 0xFF0F) ||
           (cp >= 0xFF1A && cp <= 0xFF20) ||
           (cp >= 0xFE10 && cp <= 0xFE1F) ||
           (cp >= 0xFE30 && cp <= 0xFE4F);
}

uint8_t translit_first_letter(const char *utf8)
{
    if (utf8 == NULL) return TRANSLIT_OTHER;
    const bool jp_hint = title_has_kana(utf8);
    const char *p = utf8;
    while (*p != '\0') {
        size_t n = 0;
        uint32_t cp = utf8_decode(p, &n);
        if (cp == 0xFFFD) {
            p += n;
            continue;
        }
        if (is_ignored_punct(cp)) {
            p += n;
            continue;
        }
        /* 数字/特殊符号：直接 #（前导标点会被跳过） */
        if (cp < 0x80) {
            if (cp >= 'A' && cp <= 'Z') return (uint8_t)(cp - 'A');
            if (cp >= 'a' && cp <= 'z') return (uint8_t)(cp - 'a');
            return TRANSLIT_OTHER;
        }
        if (cp >= 0xAC00 && cp <= 0xD7A3) {
            /* 常见姓氏优先 */
            const size_t syl_len = n;
            for (size_t i = 0; i < sizeof(korean_surname) /
                                        sizeof(korean_surname[0]); i++) {
                const char *s = korean_surname[i].syl;
                size_t sl = strlen(s);
                if (sl == syl_len && memcmp(p, s, sl) == 0) {
                    return (uint8_t)(korean_surname[i].letter - 'A');
                }
            }
            return (uint8_t)hangul_letter(cp);
        }
        if (cp >= 0x3041 && cp <= 0x30F6) {
            return (uint8_t)kana_letter(cp);
        }
        if ((cp >= 0x3400 && cp <= 0x9FFF) ||
            (cp >= 0xF900 && cp <= 0xFAFF)) {
            /* 日文地名/姓氏即使标题里没有假名也要优先识别 */
            for (size_t i = 0; i < sizeof(jp_place) / sizeof(jp_place[0]); i++) {
                const char *nm = jp_place[i].name;
                size_t nl = strlen(nm);
                if (strncmp(p, nm, nl) == 0) {
                    return (uint8_t)(jp_place[i].letter - 'A');
                }
            }
            for (size_t i = 0; i < sizeof(jp_surname) /
                                        sizeof(jp_surname[0]); i++) {
                const char *nm = jp_surname[i].name;
                size_t nl = strlen(nm);
                if (strncmp(p, nm, nl) == 0) {
                    return (uint8_t)(jp_surname[i].letter - 'A');
                }
            }
            if (!jp_hint) {
                for (size_t i = 0; i < sizeof(cn_surname) /
                                            sizeof(cn_surname[0]); i++) {
                    const char *nm = cn_surname[i].ch;
                    size_t nl = strlen(nm);
                    if (nl == n && memcmp(p, nm, nl) == 0) {
                        return (uint8_t)(cn_surname[i].letter - 'A');
                    }
                }
            }
            int letter = jp_hint ? han_jp_letter(cp) : han_cn_letter(cp);
            return (uint8_t)((letter < 0) ? TRANSLIT_OTHER : letter);
        }
        return TRANSLIT_OTHER;
    }
    return TRANSLIT_OTHER;
}
