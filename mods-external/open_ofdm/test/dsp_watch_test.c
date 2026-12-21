/* dsp_watch_test: the 4-antenna DSP watchdog on slice patterns taken from flight logs.
 * cc -std=gnu11 -Iview test/dsp_watch_test.c -o /tmp/dsp_watch_test && /tmp/dsp_watch_test */
#include <stdio.h>
#include <string.h>
#include "dsp_watch.h"

/* S stuck (strong band, symbols carry nothing), N a slice cut by a demod restart (few symbols measured),
 * H healthy, Q silence (no transmitter), F fade (weak band, bad symbols) */
static void slice(dsp_watch_t *w, char c) {
    const int n = c == 'N' ? 40 : 6000;
    for (int i = 0; i < n; i++) {
        switch (c) {
        case 'S': dw_sym(w, 4.0f, i % 10 < 4, 0.45); break;
        case 'N': dw_sym(w, 4.0f, 0, 0.45); break;
        case 'H': dw_sym(w, 2.0f, 1, 0.02); break;
        case 'Q': dw_sym(w, 0.1f, i % 100 >= 89, i % 3 ? 0.0 : 1.2); break;
        case 'F': dw_sym(w, 0.3f, i % 2, 0.5); break;
        }
    }
}

/* first slice at which it fires, -1 if never */
static int play(const char *p) {
    dsp_watch_t w;
    uint64_t t = 0;
    dw_start(&w, t);
    t += DW_QUIET_US;                       /* past the quiet time after a start */
    w.t0 = t;
    for (int i = 0; p[i]; i++) {
        slice(&w, p[i]);
        t += DW_SLICE_US;
        if (dw_tick(&w, t)) return i;
    }
    return -1;
}

int main(void) {
    int bad = 0;
    struct { const char *name, *pat; int fire; } c[] = {
        /* 20795-807: restarts 2..6 per 2 s, gain stuck at +41..+45 dB */
        { "stuck, 2 restarts/2 s", "SSSNSSSNSSSNSSSNSSSNSSSN", 1 },
        { "stuck, 4 restarts/2 s", "SNSNSNSNSNSNSNSNSNSNSNSN", 1 },
        { "stuck, 6 restarts/2 s", "SNNSNNNSNNSNNNSNNSNNNSNNSNNNSNNS", 1 },
        /* 20481-84, 20494-95: stuck between restarts, about 3 of 8 slices cut */
        { "stuck, 3 restarts/2 s", "SSNSNSSNSSNSNSSNSSNSNSSN", 1 },
        { "stuck, no restart", "SSSSSSSS", 1 },
        { "healthy", "HHHHHHHHHHHHHHHHHHHHHHHH", 0 },
        { "healthy with restarts", "HNHHNHNHHHNHHNHNHHHNHHNH", 0 },
        { "silence", "QQQQQQQQQQQQQQQQQQQQQQQQ", 0 },
        { "fade", "FFFFFFFFFFFFFFFFFFFFFFFF", 0 },
        { "fade into silence and back", "HHFFFQQQQQQQQNNFFHHHHHHH", 0 },
        { "short stuck bursts", "SSSSHHHHSSSSHHHHSSSSHHHHSSSSHHHH", 0 },
        { "one in three stuck", "SHHSHHSHHSHHSHHSHHSHHSHH", 0 },
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        const int at = play(c[i].pat), ok = (at >= 0) == c[i].fire;
        printf("%-28s %s (fires at slice %d)\n", c[i].name, ok ? "ok" : "WRONG", at);
        bad += !ok;
    }
    printf("%s\n", bad ? "FAIL" : "all ok");
    return bad != 0;
}
