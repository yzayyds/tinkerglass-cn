/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test for record.c's "all 60 pictures" and wbdiv.h: DJI's recorder is a few variables here, its media service a
 * folder that looks like /proc. cc -I../../../device/sdk -I.. -o t record_test.c -lm; runs on little-endian hosts. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "../wbdiv.h"

static char g_proc[64];
#define FAKE g_proc
static int t_get(const wbdiv_t *w) { return wbdiv_get(w, FAKE); }
static int t_find(wbdiv_t *w) { return wbdiv_find(w, FAKE); }
static int t_set(const wbdiv_t *w, uint32_t t) { return wbdiv_set(w, FAKE, t); }
#define wbdiv_get(w, p) t_get(w)
#define wbdiv_find(w, p) t_find(w)
#define wbdiv_set(w, p, t) t_set(w, t)
#include "../record.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SLOT(s) (fabs(g_slot - (s)) < 1e-9)
static const char *g_set = "1";
static void h_log(char level, const char *who, const char *fmt, ...)
{
    va_list a;
    (void)level; (void)who;
    va_start(a, fmt); if (getenv("VERBOSE")) { vprintf(fmt, a); puts(""); } va_end(a);
}
static int h_cfg(const char *m, const char *k, char *o, int n) { (void)m; return snprintf(o, (size_t)n, "%s", strcmp(k, "rec_all") ? "0" : g_set); }
static const tg_host HOST = { .sdk = "1", .mod_id = "open_ofdm", .log = h_log, .cfg_get = h_cfg };

/* ---- what the others do ---- */
static double g_slot;
void ofdm_times_began(int64_t t0) { (void)t0; }
void ofdm_times_stopped(void) {}
void ofdm_times_dropped(void) {}
void ofdm_times_slot(double s) { g_slot = s; }
void ofdm_times_step(const tg_host *h, int idle, int recording) { (void)h; (void)idle; (void)recording; }
int ofdm_stock_ui_active(void) { return 1; }

static uint8_t g_rm[64];
static int g_state = IDLE, g_sets, g_gets, g_set_busy;
static uint32_t g_num = DJI_NUM, g_den = DJI_DEN;
static void *rm_get(void) { return g_rm; }
static int rm_start(void *r) { (void)r; g_state = STARTING; return 0; }
static int rm_stop(void *r) { (void)r; g_state = STOPPING; return 0; }
static int rm_state(void *r) { (void)r; return g_state; }
static int p_get(void *h, rec_param_t *p) { (void)h; g_gets++; p->fps_num = g_num; p->fps_den = g_den; return 0; }
static int p_set(void *h, rec_param_t *p)
{
    (void)h;
    CHECK(p->mask == PARAM_FPS);
    if (g_state != IDLE) g_set_busy++;          /* DJI would end the file and begin another */
    g_num = p->fps_num; g_den = p->fps_den; g_sets++;
    return 0;
}

/* ---- a media service: the library's code at LIB, two heaps, its memory a sparse file ---- */
#define LIB  0x100000ull
#define HEAP 0x200000ull
static void mem_at(uint64_t at, const void *b, size_t n)
{
    char p[128];
    snprintf(p, sizeof p, "%s/955/mem", g_proc);
    const int fd = open(p, O_RDWR | O_CREAT, 0600);
    CHECK(pwrite(fd, b, n, (off_t)at) == (ssize_t)n);
    close(fd);
}
static int g_plane = 5;
static void object(uint64_t at, uint32_t type, int there)
{
    uint8_t o[WB_SIZE] = { 0 };
    const uint64_t vt = there ? LIB + WB_VTABLE : 0, disp = 0x1234, port = 0x5678;
    memcpy(o, &vt, 8); memcpy(o + WB_OPEN, &disp, 8); memcpy(o + WB_PORT, &port, 8); memcpy(o + WB_TYPE, &type, 4);
    o[WB_PLANE] = (uint8_t)g_plane;
    mem_at(at, o, sizeof o);
}
static int type_at(uint64_t at)
{
    char p[128];
    uint32_t t = 99;
    snprintf(p, sizeof p, "%s/955/mem", g_proc);
    const int fd = open(p, O_RDONLY);
    if (pread(fd, &t, 4, (off_t)(at + WB_TYPE)) != 4) t = 99;
    close(fd);
    return (int)t;
}
static void text(const char *name, const char *s, size_t n)
{
    char p[128];
    snprintf(p, sizeof p, "%s/955/%s", g_proc, name);
    FILE *f = fopen(p, "wb"); fwrite(s, 1, n, f); fclose(f);
}

static void steps(int n, int on, int refresh) { while (n-- > 0) ofdm_record_step(on, -1, refresh); }
static void record(int refresh) { ofdm_record_press(OFDM_RECORD_BY_QUICK_BAR, 0); steps(1, 1, refresh); g_state = RECORDING; steps(4, 1, refresh); }
static void stop(int refresh) { ofdm_record_press(OFDM_RECORD_BY_QUICK_BAR, 0); steps(2, 1, refresh); g_state = IDLE; steps(2, 1, refresh); }
#define OURS (g_num == OUR_NUM && g_den == OUR_DEN)
#define DJIS (g_num == DJI_NUM && g_den == DJI_DEN)

int main(void)
{
    static const uint32_t LOOP[4] = { 0xb9427268, 0x71000d1f, 0x540001c0, 0x7100051f };
    const uint64_t A = HEAP + 0x4320, B = HEAP + 0x180010;
    char p[128];
    strcpy(g_proc, "/tmp/wbdiv-XXXXXX");
    CHECK(mkdtemp(g_proc) != NULL);
    snprintf(p, sizeof p, "%s/955", g_proc); mkdir(p, 0700);
    text("cmdline", "/system/bin/dji_media_server", 29);
    const char *maps = "100000-120000 r-xp 00000000 fd:00 77 /system/lib64/libOmxLcdcWBSource.so\n"
                       "200000-400000 rw-p 00000000 00:00 0 [anon:libc_malloc]\n400000-500000 rw-p 00000000 00:05 9 /dev/ion\n";
    text("maps", maps, strlen(maps));
    mem_at(0x4fffff, "", 1);
    mem_at(LIB + WB_LOOP, LOOP, sizeof LOOP);
    object(A, WB_SECOND, 1);

    H = &HOST;
    R.get = rm_get; R.start = rm_start; R.stop = rm_stop; R.state = rm_state;
    E.get = p_get; E.set = p_set;
    memcpy(g_rm + RM_HANDLE, &(void *){ g_rm }, sizeof(void *));

    /* ---- the setting off: DJI's service is not even asked ---- */
    g_set = "0"; steps(30, 1, 10000); record(10000); stop(10000); record(16667); stop(16667); CHECK(!g_gets && !g_sets && type_at(A) == WB_SECOND);
    g_set = "1"; E.looked = 0;

    /* ---- the panel at 100 Hz, and the setting off: nothing is touched ---- */
    steps(4, 1, 10000); record(10000); CHECK(type_at(A) == WB_SECOND && !g_sets && SLOT(0.020)); stop(10000);
    g_set = "0"; steps(4, 1, 16667); record(16667); CHECK(type_at(A) == WB_SECOND && !g_sets && SLOT(2 * 16667e-6)); stop(16667); g_set = "1";

    /* ---- at 60 Hz: rate and every refresh while it records, both back after it ---- */
    steps(1, 1, 16667); CHECK(type_at(A) == WB_SECOND && DJIS);
    record(16667); CHECK(type_at(A) == WB_EVERY && OURS && SLOT(16667e-6));
    stop(16667); CHECK(type_at(A) == WB_SECOND && DJIS && g_sets == 2);

    /* ---- the panel changes on the way: begun at 100 Hz it stays at every second one; begun at 60 the type goes with it ---- */
    steps(1, 1, 10000); record(10000); CHECK(type_at(A) == WB_SECOND && DJIS);
    steps(4, 1, 16667); CHECK(type_at(A) == WB_SECOND && DJIS && SLOT(2 * 16667e-6)); stop(16667);
    CHECK(g_sets == 2 && !g_set_busy);
    record(16667); CHECK(type_at(A) == WB_EVERY && OURS);
    steps(1, 1, 10000); CHECK(type_at(A) == WB_SECOND && OURS && SLOT(0.020));
    steps(1, 1, 16667); CHECK(type_at(A) == WB_EVERY); stop(16667);
    CHECK(type_at(A) == WB_SECOND && DJIS && g_sets == 4 && !g_set_busy);

    /* ---- DJI sets its own type, or makes the object anew elsewhere, on the way ---- */
    steps(1, 1, 16667); record(16667);
    object(A, WB_SECOND, 1); steps(1, 1, 16667); CHECK(type_at(A) == WB_EVERY);
    object(A, WB_EVERY, 0); object(B, WB_SECOND, 1); steps(1, 1, 16667); CHECK(type_at(B) == WB_EVERY);
    stop(16667); CHECK(type_at(B) == WB_SECOND && DJIS);

    /* ---- the viewer goes while it records ---- */
    record(16667); steps(1, 0, 0); CHECK(type_at(B) == WB_SECOND); g_state = IDLE; steps(2, 0, 0); CHECK(DJIS);

    /* ---- DJI had every refresh already (an aircraft of 60 fps): left so ---- */
    object(B, WB_EVERY, 1); steps(1, 1, 16667); record(16667); stop(16667); CHECK(type_at(B) == WB_EVERY); object(B, WB_SECOND, 1);

    /* ---- its stop() gives the plane back before the worker comes round: DJI's type returns all the same ---- */
    record(16667); CHECK(type_at(B) == WB_EVERY);
    g_plane = 0xff; object(B, WB_EVERY, 1); stop(16667); CHECK(type_at(B) == WB_SECOND && DJIS && !E.every);

    /* ---- no object until 3 s after the recorder says it records ---- */
    object(B, WB_SECOND, 0); memset(&E.div, 0, sizeof E.div); g_plane = 5;
    record(16667); steps(8, 1, 16667); CHECK(E.fails && E.fails < FAILS);
    object(B, WB_SECOND, 1); steps(5, 1, 16667); CHECK(type_at(B) == WB_EVERY); stop(16667); CHECK(type_at(B) == WB_SECOND && DJIS);

    /* ---- one that runs and one that does not: the one that runs ---- */
    g_plane = 0xff; object(A, WB_SECOND, 1); g_plane = 5; memset(&E.div, 0, sizeof E.div);
    record(16667); CHECK(type_at(B) == WB_EVERY && type_at(A) == WB_SECOND); stop(16667); CHECK(type_at(B) == WB_SECOND);

    /* ---- the panel back at 100 Hz before the rate is: a start gives it back first, and never while it records ---- */
    g_state = IDLE; ofdm_record_press(OFDM_RECORD_BY_QUICK_BAR, 0); g_state = IDLE; CHECK(OURS); /* a start that came to nothing */
    steps(1, 1, 10000); record(10000); CHECK(DJIS && type_at(B) == WB_SECOND); stop(10000); CHECK(!g_set_busy);

    /* ---- two such objects, or another firmware: no word written, given up for this recording, rate given back ---- */
    object(A, WB_SECOND, 1); object(B, WB_SECOND, 1); memset(&E.div, 0, sizeof E.div);
    steps(1, 1, 16667); record(16667); steps(25, 1, 16667); CHECK(type_at(A) == WB_SECOND && type_at(B) == WB_SECOND && E.fails == FAILS && SLOT(2 * 16667e-6));
    stop(16667); CHECK(DJIS && !E.fails);
    object(B, WB_SECOND, 0); mem_at(LIB + WB_LOOP, "xxxx", 4); memset(&E.div, 0, sizeof E.div);
    record(16667); CHECK(type_at(A) == WB_SECOND); stop(16667); mem_at(LIB + WB_LOOP, LOOP, sizeof LOOP);

    /* ---- only the vtable's address, with noughts after it: not an object ---- */
    object(A, WB_SECOND, 0); { const uint64_t vt = LIB + WB_VTABLE, no = 0; mem_at(A, &vt, 8); mem_at(A + WB_PORT, &no, 8); } mem_at(A + WB_TYPE, "\0\0\0", 4);
    record(16667); steps(25, 1, 16667); CHECK(type_at(A) == 0 && E.fails == FAILS && !E.every && !E.div.pid); stop(16667); object(A, WB_SECOND, 1);

    /* ---- the UI died while it recorded: the next one finds rate and type, and gives both back ---- */
    record(16667); CHECK(type_at(A) == WB_EVERY && OURS);
    g_state = IDLE; g_ours = 0;
    memset(&E.div, 0, sizeof E.div); E.looked = E.rate = E.every = E.rounds = E.fails = E.wait = 0; E.num = DJI_NUM; E.den = DJI_DEN; E.was = WB_SECOND;
    steps(2, 0, 0); CHECK(type_at(A) == WB_SECOND && DJIS && !g_set_busy);

    /* ---- the recording waits for the panel (view/panel_first.h): begun right after it, when the status file still has the
     * old refresh, it is made for the new one all the same. Back at 100 Hz the same the other way round ---- */
    E.looked = LOOKS;
    ofdm_record_files(g_proc);
    char panel[128];
    snprintf(panel, sizeof panel, "%s/" PANEL_FILE, g_proc);
    steps(SETTLE_ROUNDS, 1, 10000);
    word_write(panel, PANEL_SOON); steps(1, 1, 10000);
    ofdm_record_press(OFDM_RECORD_BY_QUICK_BAR, 0); steps(4, 1, 10000); CHECK(g_state == IDLE && g_gate.pending && DJIS);
    word_write(panel, PANEL_SLOW); steps(1, 1, 10000); CHECK(g_state == STARTING && OURS);
    g_state = RECORDING; steps(2, 1, 10000); CHECK(type_at(A) == WB_EVERY && SLOT(PANEL_60HZ * 1e-6));
    word_write(panel, PANEL_FREE); steps(1, 1, 16667); CHECK(type_at(A) == WB_SECOND && SLOT(0.020));
    stop(10000); CHECK(DJIS && !g_set_busy && word_read(g_recorder) == REC_OFF);
    word_write(panel, PANEL_SLOW); record(10000); CHECK(OURS && type_at(A) == WB_EVERY); stop(16667);      /* not waited for */
    /* interrupted for the panel, it goes on with all 60 */
    word_write(panel, PANEL_FREE); record(10000); CHECK(DJIS);
    word_write(panel, PANEL_PAUSE); steps(1, 1, 10000); CHECK(g_state == STOPPING); g_state = IDLE; steps(1, 1, 10000); CHECK(g_state == IDLE);
    steps(REC_HOLD + 4, 1, 10000); CHECK(g_state == IDLE && g_gate.pending);       /* a viewer that ends leaves it at that */
    word_write(panel, PANEL_SLOW); steps(1, 1, 10000); CHECK(g_state == STARTING && OURS); g_state = RECORDING;
    steps(1, 1, 10000); CHECK(type_at(A) == WB_EVERY); stop(16667); CHECK(DJIS && type_at(A) == WB_SECOND);

    snprintf(p, sizeof p, "rm -r '%s'", g_proc);
    CHECK(system(p) == 0);
    puts(fails ? "record: FAILED" : "record: all passed");
    return fails != 0;
}
