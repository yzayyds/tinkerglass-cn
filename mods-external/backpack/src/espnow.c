// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "espnow.h"

/* MD5 (RFC 1321) of a message of at most 119 bytes: two blocks, far more than a bind phrase's define needs */
static void md5(const uint8_t *in, size_t n, uint8_t out[16]) {
    static const uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
    static const uint8_t r[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    uint8_t m[128] = { 0 };
    const size_t len = n < 56 ? 64 : 128;
    memcpy(m, in, n);
    m[n] = 0x80;
    for (int i = 0; i < 8; i++) m[len - 8 + i] = (uint8_t)((uint64_t)n * 8 >> (8 * i));
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    for (size_t block = 0; block < len; block += 64) {
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], w[16];
        for (int i = 0; i < 16; i++) {
            const uint8_t *p = m + block + 4 * i;
            w[i] = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        }
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            const uint32_t x = a + f + k[i] + w[g];
            const int s = r[i / 16 * 4 + i % 4];
            a = d;
            d = c;
            c = b;
            b += x << s | x >> (32 - s);
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)(h[i / 4] >> (8 * (i % 4)));
}

void espnow_uid(const char *phrase, uint8_t uid[6]) {
    static const char head[] = "-DMY_BINDING_PHRASE=\"";
    uint8_t text[119], sum[16];
    const size_t h = sizeof head - 1;
    size_t n = strlen(phrase);
    if (n > sizeof text - h - 1) n = sizeof text - h - 1;
    memcpy(text, head, h);
    memcpy(text + h, phrase, n);
    text[h + n] = '"';
    md5(text, h + n + 1, sum);
    memcpy(uid, sum, 6);
    uid[0] &= (uint8_t)~1;          /* a unicast address */
}

#define HEADER 24               /* management frame: control, duration, three addresses, sequence */
#define VENDOR (HEADER + 8)     /* category, Espressif's OUI, four random bytes */

int espnow_body(const uint8_t *f, size_t n, const uint8_t uid[6], const uint8_t **body, size_t *size) {
    static const uint8_t oui[] = { 0x18, 0xfe, 0x34 };
    if (n < VENDOR + 7 || f[0] != 0xd0 || f[HEADER] != 0x7f || memcmp(f + HEADER + 1, oui, 3)) return 0;
    if (memcmp(f + 10, uid, 6)) return 0;                                   /* the sender */
    const uint8_t *e = f + VENDOR;          /* element: dd, length, OUI, type 4, version, payload */
    if (e[0] != 0xdd || e[1] < 5 || (size_t)e[1] + 2 > n - VENDOR || memcmp(e + 2, oui, 3) || e[5] != 4) return 0;
    *body = e + 7;
    *size = (size_t)e[1] - 5;
    return 1;
}

size_t espnow_frame(uint8_t *f, size_t cap, const uint8_t da[6], const uint8_t sa[6], const uint8_t *body, size_t n) {
    static const uint8_t oui[] = { 0x18, 0xfe, 0x34 };
    if (n > 250 || VENDOR + 7 + n > cap) return 0;
    memset(f, 0, HEADER);
    f[0] = 0xd0;                            /* management, action; duration and sequence: the firmware's */
    memcpy(f + 4, da, 6);
    memcpy(f + 10, sa, 6);
    memcpy(f + 16, sa, 6);
    f[HEADER] = 0x7f;                       /* vendor specific, Espressif */
    memcpy(f + HEADER + 1, oui, 3);
    static int seeded;
    if (!seeded) { srand((unsigned)time(NULL) ^ (unsigned)getpid()); seeded = 1; }
    for (int i = 0; i < 4; i++) f[HEADER + 4 + i] = (uint8_t)rand();
    uint8_t *e = f + VENDOR;
    e[0] = 0xdd;
    e[1] = (uint8_t)(5 + n);
    memcpy(e + 2, oui, 3);
    e[5] = 4;                               /* ESP-NOW */
    e[6] = 1;                               /* version */
    memcpy(e + 7, body, n);
    return VENDOR + 7 + n;
}
