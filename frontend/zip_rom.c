/* A ROM inside a zip archive (stored or deflated). Written for Top Gear 3K Revival from the published
 * zip format; the inflate is stb_image's (public domain).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

typedef unsigned char u8;
static unsigned g2(const u8 *p) { return p[0] | p[1] << 8; }
static unsigned g4(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }

/* z, n: the whole archive. Returns the first entry of a ROM's size that ok() accepts; else some entry of a
   plausible size (so the caller can say what is wrong with it); else NULL. Copier headers are dropped.
   *why: 0 fine, 1 no ROM in it, 2 there is one but it is locked or packed in a way we cannot read. */
u8 *zip_find_rom(const u8 *z, size_t n, int (*ok)(const u8 *, size_t), size_t *size, int *why) {
    u8 *spare = NULL; size_t spare_n = 0; *why = 1; *size = 0;
    if (n < 22) return NULL;
    size_t e = n - 22, stop = n > 22 + 65535 ? n - 22 - 65535 : 0;
    while (g4(z + e) != 0x06054B50) { if (e == stop) return NULL; e--; }
    unsigned count = g2(z + e + 10); size_t d = g4(z + e + 16);
    for (unsigned i = 0; i < count; i++) {
        if (d > n || n - d < 46 || g4(z + d) != 0x02014B50) break;
        unsigned flags = g2(z + d + 8), method = g2(z + d + 10);
        size_t cs = g4(z + d + 20), us = g4(z + d + 24), lo = g4(z + d + 42);
        d += 46 + (size_t)g2(z + d + 28) + g2(z + d + 30) + g2(z + d + 32);
        if (us < 0x8000 || us > 0x800200 || (us % 1024 != 0 && us % 1024 != 512)) continue;
        if ((flags & 1) || (method != 0 && method != 8)) { if (!spare) *why = 2; continue; }
        if (lo > n || n - lo < 30 || g4(z + lo) != 0x04034B50) continue;
        size_t at = lo + 30 + g2(z + lo + 26) + g2(z + lo + 28);
        if (at > n || cs > n - at || (method == 0 && cs != us)) continue;
        u8 *b = malloc(us); if (!b) continue;
        if (method == 0) memcpy(b, z + at, us);
        else if (stbi_zlib_decode_noheader_buffer((char *)b, (int)us, (const char *)z + at, (int)cs) != (int)us) { free(b); continue; }
        size_t head = us % 1024; us -= head; if (head) memmove(b, b + head, us);
        if (ok(b, us)) { free(spare); *size = us; *why = 0; return b; }
        if (!spare) { spare = b; spare_n = us; *why = 0; } else free(b);
    }
    *size = spare_n; return spare;
}
