// SPDX-License-Identifier: AGPL-3.0-or-later
/* The hook's two-phase loops (iqp_ph8x2_loop2/4, ARM assembly) against the same arithmetic in plain C, on random ring
 * words and shifts. Built for ARM without a C library and run in qemu-arm: exit code 0 when every halfword agrees. */
#include <stdint.h>
#include "../view/iq_pack.h"

static uint8_t lut[IQP_LUT_SIZE];
static uint32_t x = 88172645u;
static uint32_t rnd(void) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
static uint32_t word(void) { return ((rnd() % 8192u - 4096u) & 0xffffu) | ((rnd() % 8192u - 4096u) << 16); }
static uint32_t shadd(uint32_t a, uint32_t b)
{
    const int32_t i = ((int16_t)(a & 0xffffu) + (int16_t)(b & 0xffffu)) >> 1, q = ((int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1;
    return ((uint32_t)i & 0xffffu) | ((uint32_t)q << 16);
}
static void sys_exit(int code) { register int r0 __asm__("r0") = code; register int r7 __asm__("r7") = 1; __asm__ volatile("svc 0" :: "r"(r0), "r"(r7)); }
int main(void)
{
    iqp_build_phase_lut(lut);
    static uint32_t ring[4 * 64];
    static uint16_t out[64];
    uint32_t bad = 0;
    for (uint32_t t = 0; t < 4000u; t++) {
        for (int i = 0; i < 4 * 64; i++) ring[i] = word();
        const uint32_t sa = rnd() % (IQP_SHIFT_MAX_PHASE8 + 1u), sb = rnd() % (IQP_SHIFT_MAX_PHASE8 + 1u), st = (t & 1) ? 4u : 2u;
        if (st == 4u) iqp_ph8x2_loop4(ring, out, out + 64, sa, sb, lut); else iqp_ph8x2_loop2(ring, out, out + 64, sa, sb, lut);
        for (int k = 0; k < 64; k++) {
            const uint32_t *s = ring + st * (uint32_t)k;
            const uint32_t a = st == 4u ? shadd(s[0], s[2]) : s[0], b = st == 4u ? shadd(s[1], s[3]) : s[1];
            bad += out[k] != (uint16_t)(iqp_phase_byte(a, sa, lut) | iqp_phase_byte(b, sb, lut) << 8);
        }
    }
    return bad ? 1 : 0;
}
__attribute__((naked, noreturn)) void _start(void) { __asm__ volatile("bl main\n\tbl sys_exit_from_main\n\t"); }
void sys_exit_from_main(int code) { sys_exit(code); for (;;) { } }
