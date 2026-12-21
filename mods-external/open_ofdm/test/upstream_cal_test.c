/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* "DSP 4 antennas (upstream)": the factory trims as earlynerd's view of 1d34efe reads them, and the command numbers that
 * view/s2_radio.c sends, against his header in ant4u/.
 * cc -Wall -Wextra -o t test/upstream_cal_test.c && ./t */
#include <stdio.h>
#include <string.h>
#include "../view/amt_trim.h"
#include "../ant4u/hook/s2/s2_l1c_amt_lite.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* as in view/s2_radio.c */
#define S2_U_AMT_RC_BOTH     2u
#define S2_U_AMT_SET_RX_TRIM 9u
#define S2_U_AMT_CAL_DCOC    10u

int main(void) {
    CHECK(S2_AMT_LITE_SET_RX_TRIM == S2_U_AMT_SET_RX_TRIM && S2_AMT_LITE_CAL_DCOC == S2_U_AMT_CAL_DCOC);
    CHECK(S2_AMT_LITE_MEASURE_RC == 6 && S2_AMT_LITE_SET_CALIBRATION == 2 && S2_AMT_LITE_CONFIGURE == 3);
    CHECK(S2_AMT_LITE_QUERY == 1 && S2_AMT_LITE_START == 4 && S2_AMT_LITE_STOP == 5 && S2_AMT_LITE_SET_NCO == 8);
    (void)S2_U_AMT_RC_BOTH;

    static uint8_t f[AMT_TRIM_FILE_MIN];
    int8_t t[4] = { 9, 9, 9, 9 };
    CHECK(!amt_trim_parse(NULL, 0, 5800, t) && !t[0] && !t[3]);
    CHECK(!amt_trim_parse(f, sizeof f, 5800, t));                    /* no "SDRH" */
    memcpy(f, "SDRH", 4);
    CHECK(!amt_trim_parse(f, sizeof f - 1, 5800, t));                /* too short */
    uint8_t *p = f + 0x50;
    for (int a = 0; a < 4; a++)
        for (int i = 0; i < 15; i++) {
            p[0x608 + a * 30 + i * 2]     = (uint8_t)(int8_t)(a * 3 - i);   /* LNA on */
            p[0x608 + a * 30 + i * 2 + 1] = 99;                              /* bypassed: never used */
        }
    /* step 0 means 20 MHz: 5917 MHz -> (192 / 20) * 2 + 1 = 19 -> 14 */
    CHECK(amt_trim_parse(f, sizeof f, 5917, t));
    CHECK(t[0] == -12 && t[1] == -11 && t[2] == -8 && t[3] == -5);
    /* 5658 MHz lies below 5725: index 1 with 20 MHz steps */
    CHECK(amt_trim_parse(f, sizeof f, 5658, t) && t[0] == -1 && t[1] == 2 && t[2] == 5 && t[3] == 8);
    /* 10 MHz steps for antenna 2: 5745 -> 2; antenna 0 still 20 MHz -> 3 */
    p[0x7c + 2] = 10;
    CHECK(amt_trim_parse(f, sizeof f, 5745, t) && t[2] == 4 && t[0] == -3);
    /* 40 MHz for antenna 3: 5805 -> (80 / 40) * 4 + 1 = 9 */
    p[0x7c + 3] = 40;
    CHECK(amt_trim_parse(f, sizeof f, 5805, t) && t[3] == 9 - 9);
    p[0x608 + 1 * 30 + 1 * 2] = (uint8_t)(int8_t)40;                   /* clamped */
    CHECK(amt_trim_parse(f, sizeof f, 5658, t) && t[1] == 12);
    const int8_t q[4] = { -2, 0, 1, -1 };
    CHECK(amt_trim_pack(q) == 0xff0100feu);
    printf(fails ? "%d FAILED\n" : "upstream_cal: ok\n", fails);
    return fails != 0;
}
