#ifndef MHA2_CP1252_H
#define MHA2_CP1252_H

#include <stddef.h>
#include <stdint.h>

/* Windows-1252 (the game's ANSI code page) <-> Unicode. 0x00..0x7F and 0xA0..0xFF map
 * 1:1 (ISO-8859-1); 0x80..0x9F carry the typographic characters (euro, curly quotes,
 * ellipsis, dashes ...). The five undefined bytes map to the same C1 code points, like
 * MultiByteToWideChar on Windows. Header-only so tests/ can check the table. */
static inline uint32_t cp1252_to_codepoint(uint8_t ch) {
    static const uint16_t c1[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, /* 80-87 */
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F, /* 88-8F */
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, /* 90-97 */
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178, /* 98-9F */
    };
    return (ch >= 0x80u && ch <= 0x9Fu) ? c1[ch - 0x80u] : ch;
}

/* Inverse of cp1252_to_codepoint(); -1 if the code point has no Windows-1252 byte. */
static inline int cp1252_from_codepoint(uint32_t cp) {
    if (cp < 0x80u || (cp >= 0xA0u && cp <= 0xFFu)) return (int)cp;
    for (unsigned b = 0x80u; b <= 0x9Fu; b++) {
        if (cp1252_to_codepoint((uint8_t)b) == cp) return (int)b;
    }
    return -1;
}

/* Append the UTF-8 encoding of a BMP code point (1..3 bytes); returns bytes written. */
static inline size_t utf8_put_bmp(uint32_t cp, char *dst) {
    if (cp < 0x80u) {
        dst[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    dst[0] = (char)(0xE0u | (cp >> 12));
    dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    dst[2] = (char)(0x80u | (cp & 0x3Fu));
    return 3;
}

/* UTF-8 bytes of one Windows-1252 character (at most 3). */
static inline size_t cp1252_put_utf8(uint8_t ch, char *dst) {
    return utf8_put_bmp(cp1252_to_codepoint(ch), dst);
}

#endif /* MHA2_CP1252_H */
