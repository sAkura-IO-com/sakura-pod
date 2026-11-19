# Transliteration data

`translit_han_data.c` is generated development-time data for the right-side
alphabet index.

- Chinese first-letter readings were generated with
  [pypinyin](https://github.com/mozillazg/python-pinyin) (MIT).
- Japanese kanji readings come from the Unicode Character Database
  `Unihan_Readings.txt` (`kJapaneseOn`/`kJapaneseKun`), distributed under the
  [Unicode License](https://www.unicode.org/license.txt).
- Korean uses the Revised Romanization initial-consonant algorithm plus a small
  common-surname table in `translit.c`.

Regenerate `translit_han_data.c` if the source data or language coverage changes.
The generated table is sorted by codepoint and queried with binary search.
