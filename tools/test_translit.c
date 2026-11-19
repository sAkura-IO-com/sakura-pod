/* Host test: gcc -I main tools/test_translit.c \
 *   main/core/text/translit.c main/core/text/translit_han_data.c -o /tmp/test_translit
 */
#include <stdio.h>
#include <string.h>
#include "core/text/translit.h"

typedef struct { const char *text; int letter; } tc_t;

int main(void)
{
    const tc_t cases[] = {
        { "新しい季節に", 'S' - 'A' }, { "佐藤", 'S' - 'A' },
        { "鈴木", 'S' - 'A' }, { "김", 'K' - 'A' }, { "박", 'P' - 'A' },
        { "이", 'L' - 'A' }, { "최", 'C' - 'A' },
        { "单田芳", 'S' - 'A' }, { "仇", 'Q' - 'A' },
        { "東京", 'T' - 'A' }, { "大阪", 'O' - 'A' },
        { "Poppin'Party", 'P' - 'A' }, { "az", 'A' - 'A' },
        { "123", TRANSLIT_OTHER },
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int got = translit_first_letter(cases[i].text);
        const char *ok = (got == cases[i].letter) ? "PASS" : "FAIL";
        printf("%s  %-20s got=%d expected=%d\n", ok, cases[i].text, got,
               cases[i].letter);
        if (got != cases[i].letter) failed++;
    }
    return failed ? 1 : 0;
}
