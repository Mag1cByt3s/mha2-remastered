/* Windows-1252 table (runtime/cp1252.h) vs glibc iconv's CP1252 converter for all 256
 * bytes, byte <-> code point round trip, and UTF-8 encoding of the typographic marks
 * the game's German texts use. */
#include "cp1252.h"
#include <iconv.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;

#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); g_fail++; } } while (0)

int main(void) {
    iconv_t cd = iconv_open("UTF-8", "CP1252");
    CHECK(cd != (iconv_t)-1, "iconv_open(UTF-8, CP1252) failed");

    int compared = 0, undefined = 0;
    for (int b = 0; b < 256; b++) {
        char ours[4] = { 0 };
        size_t n = cp1252_put_utf8((uint8_t)b, ours);
        CHECK(n >= 1 && n <= 3, "byte 0x%02x: %zu UTF-8 bytes", b, n);

        uint32_t cp = cp1252_to_codepoint((uint8_t)b);
        CHECK(cp1252_from_codepoint(cp) == b, "byte 0x%02x -> U+%04X does not round-trip", b, cp);

        if (cd == (iconv_t)-1) continue;
        char in[1] = { (char)b }, ref[8] = { 0 };
        char *ip = in, *op = ref;
        size_t il = 1, ol = sizeof(ref);
        iconv(cd, NULL, NULL, NULL, NULL);
        if (iconv(cd, &ip, &il, &op, &ol) == (size_t)-1) {
            /* glibc rejects the five bytes Windows-1252 leaves undefined */
            CHECK(cp >= 0x80u && cp <= 0x9Fu, "byte 0x%02x rejected by iconv but mapped to U+%04X", b, cp);
            undefined++;
            continue;
        }
        size_t rn = sizeof(ref) - ol;
        CHECK(rn == n && memcmp(ref, ours, n) == 0, "byte 0x%02x differs from iconv", b);
        compared++;
    }
    if (cd != (iconv_t)-1) iconv_close(cd);
    CHECK(compared == 251 && undefined == 5, "compared %d bytes, %d undefined (want 251 / 5)", compared, undefined);

    /* Code points outside Windows-1252 have no byte */
    CHECK(cp1252_from_codepoint(0x0100) == -1 && cp1252_from_codepoint(0x263A) == -1,
          "unmappable code points must return -1");

    /* Marks the old converters dropped: ' (0x92), ... (0x85), low-9 quote (0x82) */
    char u[4];
    CHECK(cp1252_put_utf8(0x92, u) == 3 && memcmp(u, "\xE2\x80\x99", 3) == 0, "0x92 is not U+2019");
    CHECK(cp1252_put_utf8(0x85, u) == 3 && memcmp(u, "\xE2\x80\xA6", 3) == 0, "0x85 is not U+2026");
    CHECK(cp1252_put_utf8(0x82, u) == 3 && memcmp(u, "\xE2\x80\x9A", 3) == 0, "0x82 is not U+201A");
    CHECK(cp1252_put_utf8(0xE4, u) == 2 && memcmp(u, "\xC3\xA4", 2) == 0, "0xE4 is not U+00E4");

    if (g_fail) {
        fprintf(stderr, "test_cp1252: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_cp1252: OK (%d bytes match iconv, %d undefined)\n", compared, undefined);
    return 0;
}
