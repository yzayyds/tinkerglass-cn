// SPDX-License-Identifier: AGPL-3.0-or-later
#include <stdlib.h>

#define _GNU_SOURCE
#include "../src/act.c"
#include "../src/config.c"
#include "../src/driver.c"
#include "../src/espnow.c"
#include "../src/msg.c"
#include "../src/osd.c"
#include "../src/owner.c"
#include "../src/ptr.c"
#include "../src/ring.c"

static int failed;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s (line %d)\n", what, __LINE__); failed = 1; } } while (0)

static int feed(msg_stream_t *s, const uint8_t *p, size_t n, msg_t_ *last) {
    int got = 0;
    msg_t_ m;
    for (size_t i = 0; i < n; i++)
        if (msg_feed(s, p[i], &m)) { got++; *last = m; }
    return got;
}

static size_t packet(uint8_t *p, uint16_t function, const uint8_t *d, size_t size) {
    p[0] = '$'; p[1] = 'X'; p[2] = '<'; p[3] = 0;
    p[4] = (uint8_t)function; p[5] = (uint8_t)(function >> 8);
    p[6] = (uint8_t)size; p[7] = (uint8_t)(size >> 8);
    memcpy(p + 8, d, size);
    p[8 + size] = crc8_d5(p + 3, 5 + size);
    return 9 + size;
}

static void parsing(void) {
    /* read from a backpack's port while a radio sent VTx: R1, then R5 */
    static const uint8_t real[] = { 0x24, 0x58, 0x3c, 0x00, 0x59, 0x00, 0x02, 0x00, 0x20, 0x00, 0xc0,
                                    0x24, 0x58, 0x3c, 0x00, 0x59, 0x00, 0x02, 0x00, 0x24, 0x00, 0xec };
    msg_stream_t s = { .n = 0 };
    msg_t_ m;
    CHECK(feed(&s, real, 11, &m) == 1 && m.kind == MSG_CHANNEL && m.band == 'R' && m.channel == 0 && m.mhz == 5658, "R1 as received");
    CHECK(feed(&s, real + 11, 11, &m) == 1 && m.band == 'R' && m.channel == 4 && m.mhz == 5806, "R5 as received");
    CHECK(feed(&s, real, sizeof real, &m) == 2, "two in a row");

    static const char text[] = "BOOT:MODE=BACKPACK\r\n$ $X noise $X<";
    CHECK(feed(&s, (const uint8_t *)text, strlen(text), &m) == 0, "text is nothing");
    memset(&s, 0, sizeof s);
    CHECK(feed(&s, (const uint8_t *)"ACK:HELLO\n$$", 12, &m) == 0 && feed(&s, real + 1, 10, &m) == 1, "resynchronises on a $");

    uint8_t f[64];
    const uint8_t f5800[] = { 0xa8, 0x16 }, rec[] = { 1, 0, 0 }, off[] = { 0, 30, 0 }, r5[] = { 36, 0 };
    CHECK(feed(&s, f, packet(f, MSP_SET_VTX_CONFIG, f5800, 2), &m) == 1 && m.mhz == 5800 && m.band == 'F' && m.channel == 3, "a frequency: F4");
    CHECK(feed(&s, f, packet(f, MSP_RECORDING_STATE, rec, 3), &m) == 1 && m.kind == MSG_RECORD && m.record == 1 && !m.delay_s, "record");
    CHECK(feed(&s, f, packet(f, MSP_RECORDING_STATE, off, 3), &m) == 1 && m.record == 0 && m.delay_s == 30, "stop in 30 s");
    CHECK(feed(&s, f, packet(f, 0x00b6, r5, 2), &m) == 1 && m.kind == MSG_OTHER, "another function");
    const uint8_t i36[] = { 36 }, i48[] = { 48 };
    CHECK(feed(&s, f, packet(f, MSP_SET_CHANNEL_INDEX, i36, 1), &m) == 1 && m.kind == MSG_CHANNEL && m.band == 'R' && m.channel == 4, "an index: R5");
    CHECK(feed(&s, f, packet(f, MSP_SET_CHANNEL_INDEX, i48, 1), &m) == 1 && m.kind == MSG_OTHER, "past the table");

    msg_t_ one, two;
    feed(&s, f, packet(f, MSP_SET_VTX_CONFIG, r5, 2), &one);
    feed(&s, f, packet(f, MSP_SET_VTX_CONFIG, r5, 2), &two);
    CHECK(msg_same(&one, &two), "said again");
    feed(&s, f, packet(f, MSP_SET_VTX_CONFIG, f5800, 2), &two);
    CHECK(!msg_same(&one, &two), "another channel");

    const size_t n = packet(f, MSP_SET_VTX_CONFIG, r5, 2);
    f[n - 1] ^= 1;
    CHECK(feed(&s, f, n, &m) == 0, "a bad checksum");
}

/* An action frame as an ExpressLRS TX backpack sends one: from and to the UID */
static size_t air(uint8_t *f, const uint8_t uid[6], const uint8_t *body, size_t n) {
    static const uint8_t oui[] = { 0x18, 0xfe, 0x34 };
    memset(f, 0, 24);
    f[0] = 0xd0;
    memcpy(f + 4, uid, 6);
    memcpy(f + 10, uid, 6);
    memset(f + 16, 0xff, 6);
    size_t at = 24;
    f[at++] = 0x7f;
    memcpy(f + at, oui, 3); at += 3;
    memcpy(f + at, "rand", 4); at += 4;
    f[at++] = 0xdd;
    f[at++] = (uint8_t)(n + 5);
    memcpy(f + at, oui, 3); at += 3;
    f[at++] = 4;
    f[at++] = 1;
    memcpy(f + at, body, n);
    return at + n;
}

/* from Python's hashlib */
static const uint8_t UID_TEST[6] = { 0x84, 0x4b, 0xb5, 0xa2, 0x68, 0xd7 };
static const uint8_t UID_LONG[6] = { 0xe4, 0x03, 0xe2, 0xac, 0x99, 0xa9 };

static void espnow(void) {
    uint8_t uid[6];
    espnow_uid("test phrase", uid);
    CHECK(!memcmp(uid, UID_TEST, 6), "the UID of a bind phrase");
    char long_[60];
    memset(long_, 'a', sizeof long_ - 1);
    long_[sizeof long_ - 1] = 0;
    espnow_uid(long_, uid);
    CHECK(!memcmp(uid, UID_LONG, 6), "a phrase past one MD5 block");

    uint8_t f[128], msg[32], other[6] = { 2, 2, 2, 2, 2, 2 };
    const uint8_t r5[] = { 36, 0 };
    const size_t len = packet(msg, MSP_SET_VTX_CONFIG, r5, 2), n = air(f, uid, msg, len);
    const uint8_t *body;
    size_t size;
    CHECK(espnow_body(f, n, uid, &body, &size) && size == len && !memcmp(body, msg, len), "the message in a frame");
    CHECK(!espnow_body(f, n, other, &body, &size), "another sender");
    for (size_t cut = 0; cut < n; cut++) {                  /* exactly sized: the sanitiser sees a read past it */
        uint8_t *part = malloc(cut ? cut : 1);
        memcpy(part, f, cut);
        CHECK(!espnow_body(part, cut, uid, &body, &size), "a frame cut short");
        free(part);
    }
    f[0] = 0x80;
    CHECK(!espnow_body(f, n, uid, &body, &size), "not an action frame");
    f[0] = 0xd0;
    f[24] = 4;
    CHECK(!espnow_body(f, n, uid, &body, &size), "not a vendor action");
    f[24] = 0x7f;
    f[33] = 200;
    CHECK(!espnow_body(f, n, uid, &body, &size), "a length past the end");
}

static void put_file(const char *dir, const char *name, const char *text) {
    char p[256];
    path_of(p, sizeof p, dir, name);
    CHECK(replace(p, text, strlen(text)) == 0, name);
}
static const char *file(const char *dir, const char *name) {
    static char p[256], out[1024];
    path_of(p, sizeof p, dir, name);
    slurp(p, out, sizeof out);
    return out;
}

static void acting(const char *dir) {
    char said[96];
    msg_t_ r5 = { .kind = MSG_CHANNEL, .band = 'R', .channel = 4, .mhz = 5806 };
    put_file(dir, "analog.conf", "mode=0\nband=R\nchannel=0\nfreq_mhz=5658\nlocked=1\nother=kept\n");
    act_channel(dir, &r5, said, sizeof said);
    CHECK(strstr(file(dir, "analog.conf"), "band=R\nchannel=4\nfreq_mhz=5806\n"), "the channel is kept");
    CHECK(strstr(file(dir, "analog.conf"), "other=kept") && strstr(file(dir, "analog.conf"), "mode=0"), "the rest is untouched");
    CHECK(!*file(dir, "analog.cmd"), "analog off: no command, which would start it");

    put_file(dir, "analog.conf", "mode=1\nband=R\nchannel=0\nfreq_mhz=5658\nlocked=1\n");
    act_channel(dir, &r5, said, sizeof said);
    CHECK(!strcmp(file(dir, "analog.cmd"), "set-mode analog band R ch 5 freq 5806\n"), "analog on: tuned");
    put_file(dir, "analog.cmd", "");
    act_channel(dir, &r5, said, sizeof said);
    CHECK(!*file(dir, "analog.cmd"), "the same again tunes nothing");

    char cmd[256];
    msg_t_ r1 = { .kind = MSG_CHANNEL, .band = 'R', .channel = 0, .mhz = 5658 };
    path_of(cmd, sizeof cmd, dir, "analog.cmd");
    unlink(cmd);
    mkdir(cmd, 0755);                           /* it cannot be written */
    act_channel(dir, &r1, said, sizeof said);
    CHECK(strstr(said, "not sent"), "the command is refused");
    rmdir(cmd);
    act_channel(dir, &r1, said, sizeof said);
    CHECK(!strcmp(file(dir, "analog.cmd"), "set-mode analog band R ch 1 freq 5658\n"), "the same again sends what was not");
    act_channel(dir, &r5, said, sizeof said);
    put_file(dir, "analog.cmd", "");

    msg_t_ low = { .kind = MSG_CHANNEL, .band = 'L', .channel = 0, .mhz = 5333 };
    act_channel(dir, &low, said, sizeof said);
    CHECK(!*file(dir, "analog.cmd") && strstr(file(dir, "analog.conf"), "freq_mhz=5806"), "out of the radio's range");

    act_record(dir, 1, said, sizeof said);
    CHECK(!strcmp(file(dir, "rec-toggle"), "on"), "record");
    act_record(dir, 0, said, sizeof said);
    CHECK(!strcmp(file(dir, "rec-toggle"), "off"), "stop");
    put_file(dir, "rec-toggle", "");
    put_file(dir, "analog.conf", "mode=0\n");
    act_record(dir, 1, said, sizeof said);
    CHECK(!*file(dir, "rec-toggle"), "analog off records nothing");
}

static void radio_rec(void) {
    int asked = 0;
    CHECK(!act_record_wanted(&asked, 0), "the stop a radio says as it boots is not ours");
    CHECK(act_record_wanted(&asked, 1) && act_record_wanted(&asked, 1), "a start, repeated");
    CHECK(act_record_wanted(&asked, 0), "the stop of the radio's own start");
    CHECK(!act_record_wanted(&asked, 0), "and its repeats");
}

static void send_osd(osd_t *o, const uint8_t *d, size_t n, long long now) {
    uint8_t f[128];
    msg_stream_t s = { .n = 0 };
    msg_t_ m;
    CHECK(feed(&s, f, packet(f, MSP_ELRS_SET_OSD, d, n), &m) == 1 && m.kind == MSG_OSD, "an OSD message");
    osd_take(o, &m, now);
}

/* what the picture would draw: 1 and the row's text, 0 when nothing new was left for it */
static int picture(const osd_file_t *f, uint32_t *seen, int row, char out[OSD_COLS + 1]) {
    static char cell[OSD_ROWS][OSD_COLS];
    if (!osd_file_read(f, seen, cell)) return 0;
    for (int c = 0; c < OSD_COLS; c++) out[c] = cell[row][c] ? cell[row][c] : '.';
    out[OSD_COLS] = 0;
    return 1;
}

static void osd_messages(const char *dir) {
    static const uint8_t clear[] = { MSP_OSD_CLEAR }, draw[] = { MSP_OSD_DRAW }, beat[] = { 0 },
                         hello[] = { MSP_OSD_WRITE, 2, 1, 0, 'L', 'A', 'P', ' ', '1' },
                         end[] = { MSP_OSD_WRITE, 2, OSD_COLS - 2, 0, 'A', 'B', 'C', 'D' },
                         outside[] = { MSP_OSD_WRITE, OSD_ROWS, 0, 0, 'x' };
    char path[256], row[OSD_COLS + 1];
    path_of(path, sizeof path, dir, "osd");
    static osd_t o;
    osd_open(&o, path);
    const osd_file_t *f = osd_file_map(path);
    CHECK(o.file && f, "the file is there");
    if (!o.file || !f) return;
    uint32_t seen = 0;
    CHECK(picture(f, &seen, 2, row) && row[1] == '.', "blank at first");

    send_osd(&o, clear, sizeof clear, 1000);
    send_osd(&o, hello, sizeof hello, 1000);
    CHECK(!picture(f, &seen, 2, row), "nothing shows before the draw");
    send_osd(&o, draw, sizeof draw, 1001);
    CHECK(picture(f, &seen, 2, row) && !strncmp(row, ".LAP 1.", 7), "the text, where it was written");
    osd_due(&o, 100000);
    CHECK(!picture(f, &seen, 2, row), "nothing waits after a draw");

    send_osd(&o, end, sizeof end, 2000);
    send_osd(&o, outside, sizeof outside, 2000);
    osd_due(&o, 2000 + TG_BACKPACK_OSD_DRAW_MS - 1);
    CHECK(!picture(f, &seen, 2, row), "the draw may still come");
    osd_due(&o, 2000 + TG_BACKPACK_OSD_DRAW_MS);
    CHECK(picture(f, &seen, 2, row) && !strcmp(row + OSD_COLS - 3, ".AB"), "a lost draw: shown anyway, cut at the edge");

    send_osd(&o, clear, sizeof clear, 3000);
    send_osd(&o, draw, sizeof draw, 3000);
    CHECK(picture(f, &seen, 2, row) && row[1] == '.', "cleared");

    uint8_t p[32];
    msg_stream_t s = { .n = 0 };
    msg_t_ m;
    CHECK(feed(&s, p, packet(p, MSP_ELRS_SET_OSD, beat, sizeof beat), &m) == 1 && m.kind == MSG_OTHER, "another subcommand");
    CHECK(feed(&s, p, packet(p, MSP_ELRS_SET_OSD, hello, 3), &m) == 1 && m.kind == MSG_OTHER, "a write cut short");

    send_osd(&o, hello, sizeof hello, 4000);
    send_osd(&o, draw, sizeof draw, 4000);
    osd_blank(&o);
    CHECK(picture(f, &seen, 2, row) && row[1] == '.', "blanked at once");

    send_osd(&o, hello, sizeof hello, 5000);
    send_osd(&o, hello, sizeof hello, 5000 + TG_BACKPACK_OSD_DRAW_MS - 1);
    osd_due(&o, 5000 + TG_BACKPACK_OSD_DRAW_MS);
    CHECK(picture(f, &seen, 2, row) && !strncmp(row, ".LAP 1.", 7), "writes without a draw do not put it off for ever");

    static osd_t late;
    char away[256], dir2[256], in[300];
    path_of(dir2, sizeof dir2, dir, "later");
    path_of(away, sizeof away, dir2, "osd");
    osd_open(&late, away);
    send_osd(&late, hello, sizeof hello, 6000);
    send_osd(&late, draw, sizeof draw, 6000);
    CHECK(!late.file && late.changed, "no folder yet: the text waits");
    snprintf(in, sizeof in, "%s", dir2);
    mkdir(in, 0755);
    osd_due(&late, 7000);
    CHECK(late.file && !late.changed, "and is left there once it can be");
    osd_close(&late);
}

/* the radio, shared with the network mod */
static void sharing(const char *dir) {
    char run[256], net[256], state[280], p[300], me[80], text[200];
    path_of(run, sizeof run, dir, "backpack");
    path_of(net, sizeof net, dir, TG_NETWORK_MOD);
    mkdir(run, 0755);
    mkdir(net, 0755);
    path_of(p, sizeof p, run, TG_BACKPACK_RADIO_LOCK_FILE);
    CHECK(owner_take(run) == 0 && owner_take(run) == 0, "the lock, taken again");
    const int other = open(p, O_RDONLY);
    CHECK(other >= 0 && flock(other, LOCK_SH | LOCK_NB), "held: the network mod waits");
    owner_give();
    CHECK(flock(other, LOCK_SH | LOCK_NB) == 0, "given back");
    CHECK(owner_take(run) == -1, "not while another holds it");
    close(other);
    CHECK(owner_take(run) == 0, "then again");
    CHECK(!*file(run, TG_BACKPACK_RADIO_LOCK_FILE), "nothing changed yet");
    CHECK(owner_mark(1) == 0, "marked");
    owner_give();                               /* as a crash: the mark stays */
    CHECK(*file(run, TG_BACKPACK_RADIO_LOCK_FILE) && owner_take(run) == 0, "the driver is still the copy");
    CHECK(owner_mark(0) == 0 && !*file(run, TG_BACKPACK_RADIO_LOCK_FILE), "given back: no mark");
    owner_give();
    CHECK(owner_mark(1) == -1, "not without the lock");

    path_of(state, sizeof state, net, TG_BACKPACK_RADIO_NETWORK_STATE_FILE);
    CHECK(!owner_network(run), "no state file: no link");
    tg_status_self(me, sizeof me);
    snprintf(text, sizeof text, "state=starting\nlink=wifi\n%s", me);
    put_file(net, TG_BACKPACK_RADIO_NETWORK_STATE_FILE, text);
    CHECK(owner_network(run), "a link coming up, its holder alive");
    put_file(net, TG_BACKPACK_RADIO_NETWORK_STATE_FILE, "state=up\npid=1\nstart=1\n");
    CHECK(!owner_network(run), "what a holder long gone left");
    path_of(p, sizeof p, net, TG_BACKPACK_RADIO_NETWORK_STATE_FILE);
    unlink(p);
    CHECK(symlink(p, p) == 0 && owner_network(run), "a state that cannot be read is not a free radio");
    unlink(p);
}

/* The chip's packet memory, as far as it was found there */
#define MEM_AT 0x40300000u
#define MEM_SIZE 0x4a000u
static uint8_t mem[MEM_SIZE];
static int mem_dead, mem_outside, mem_full_reads;
static int mem_read(void *ctx, uint32_t addr, uint8_t *out, int words) {
    (void)ctx;
    if (mem_dead) return -1;
    if (addr < MEM_AT || addr + 4u * (uint32_t)words > MEM_AT + MEM_SIZE) { mem_outside = 1; return -1; }
    if (words > 8) mem_full_reads++;
    memcpy(out, mem + (addr - MEM_AT), 4u * (size_t)words);
    return 0;
}
/* a frame of the radio's, its sequence number and random bytes from seq */
static void land(uint32_t at, const uint8_t uid[6], int seq, const uint8_t *body, size_t n) {
    uint8_t *f = mem + (at - MEM_AT);
    air(f, uid, body, n);
    f[22] = (uint8_t)(seq << 4);
    f[23] = (uint8_t)(seq >> 4);
    f[28] = (uint8_t)seq;
}
/* polls: the bytes of the frames that show up, one mark each, in got */
static int drain(ring_t *r, int rounds, const uint8_t uid[6], char *got) {
    uint8_t f[RING_FRAME];
    int count = 0;
    for (int i = 0; i < rounds; i++) {
        const int n = ring_next(r, f);
        const uint8_t *body;
        size_t size;
        if (n > 0 && espnow_body(f, (size_t)n, uid, &body, &size)) got[count++] = (char)body[0];
    }
    got[count] = 0;
    return count;
}

static void ringing(void) {
    static const char *const first[] = TG_BACKPACK_RING_FIRST_BUFFERS;
    const uint32_t a = (uint32_t)strtoul(first[0], NULL, 16) + TG_BACKPACK_RING_FRAME_OFFSET,
                   b = (uint32_t)strtoul(first[4], NULL, 16) + TG_BACKPACK_RING_FRAME_OFFSET,
                   far = MEM_AT + 0x20000 + TG_BACKPACK_RING_BANK_FIRST + 30u * TG_BACKPACK_RING_BUFFER_SIZE + TG_BACKPACK_RING_FRAME_OFFSET;
    const uint8_t other[6] = { 2, 2, 2, 2, 2, 2 };
    static ring_t r;
    char got[64];
    memset(mem, 0, sizeof mem);
    land(a, UID_TEST, 7, (const uint8_t *)"o", 1);
    CHECK(ring_open(&r, UID_TEST, mem_read, NULL) == 0, "opened");
    CHECK(drain(&r, 100, UID_TEST, got) == 0, "what lay there before is old");

    land(b, UID_TEST, 8, (const uint8_t *)"a", 1);
    CHECK(drain(&r, 1, UID_TEST, got) == 1 && got[0] == 'a', "a frame in a buffer in use, the first round");
    CHECK(drain(&r, 100, UID_TEST, got) == 0, "and only once");

    land(a, UID_TEST, 8, (const uint8_t *)"a", 1);
    mem[a - MEM_AT + 1] = 0x08;
    CHECK(drain(&r, 100, UID_TEST, got) == 0, "the same frame retried, in another buffer");
    land(a, UID_TEST, 9, (const uint8_t *)"b", 1);
    mem[a - MEM_AT + 1] = 0x08;
    CHECK(drain(&r, 1, UID_TEST, got) == 1 && got[0] == 'b', "a retry that is the first to arrive");

    land(far, UID_TEST, 10, (const uint8_t *)"c", 1);
    CHECK(drain(&r, RING_SLOTS / TG_BACKPACK_RING_SWEEP + 1, UID_TEST, got) == 1 && got[0] == 'c', "a buffer not yet known: found by the sweep");
    land(far, UID_TEST, 11, (const uint8_t *)"d", 1);
    CHECK(drain(&r, 1, UID_TEST, got) == 1 && got[0] == 'd', "and read every round from then on");

    land(a, other, 12, (const uint8_t *)"x", 1);
    CHECK(drain(&r, 100, UID_TEST, got) == 0, "another pair's radio");
    for (int i = 0; i < 100; i++) {             /* long after it was first seen, the frame still lies in b */
        land(a, UID_TEST, 20 + i, (const uint8_t *)"e", 1);
        CHECK(drain(&r, 1, UID_TEST, got) == 1, "each new one");
    }
    CHECK(drain(&r, 100, UID_TEST, got) == 0, "a frame left in its buffer is never taken again");

    uint8_t longest[250];
    memset(longest, 'z', sizeof longest);
    land(a, UID_TEST, 500, longest, sizeof longest);
    uint8_t f[RING_FRAME];
    const uint8_t *body;
    size_t size;
    CHECK(ring_next(&r, f) == RING_FRAME && espnow_body(f, RING_FRAME, UID_TEST, &body, &size) && size == sizeof longest, "the longest ESP-NOW has");
    /* a burst: the buffers are read in their own order, not in the order sent */
    static const char *const all[] = TG_BACKPACK_RING_FIRST_BUFFERS;
    memset(mem, 0, sizeof mem);
    CHECK(ring_open(&r, UID_TEST, mem_read, NULL) == 0, "opened again");
    static const int order[] = { 4, 0, 6, 2 };          /* the buffer the 1st, 2nd... frame lands in */
    for (int i = 0; i < 4; i++)
        land((uint32_t)strtoul(all[order[i]], NULL, 16) + TG_BACKPACK_RING_FRAME_OFFSET, UID_TEST, 4094 + i & 0xfff,
             (const uint8_t *)&"wxyz"[i], 1);
    CHECK(drain(&r, 4, UID_TEST, got) == 4 && !strcmp(got, "wxyz"), "in the order sent, across the number's wrap");

    CHECK(!mem_outside, "nothing is read outside the buffers");
    mem_dead = 1;
    CHECK(ring_next(&r, f) == -1, "a chip that cannot be read");
    CHECK(ring_open(&r, UID_TEST, mem_read, NULL) == -1, "nor opened");
    mem_dead = 0;
}

static void patching(const char *dir) {
    char src[256], dst[256], err[256], data[64];
    path_of(src, sizeof src, dir, "driver");
    path_of(dst, sizeof dst, dir, "driver.changed");
    memset(data, 'x', sizeof data);
    memcpy(data + 8, "\x01\x00\x00\x00", 4);
    const int fd0 = open(src, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd0 >= 0 && write(fd0, data, sizeof data) == sizeof data, "a driver");
    if (fd0 >= 0) close(fd0);
    memcpy(data + 20, "\x00\x00\x00\x94", 4);                 /* a call, BL */
    const int fd1 = open(src, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd1 >= 0 && write(fd1, data, sizeof data) == sizeof data, "a driver with a call");
    if (fd1 >= 0) close(fd1);
    const driver_word_t two[] = { { 8, 1, TG_BACKPACK_RADIO_LOG_LEVEL_NOW }, { 20, TG_BACKPACK_RADIO_CALL_WAS, TG_BACKPACK_RADIO_CALL_NOW } };
    CHECK(driver_patch(src, dst, sizeof data, two, 2, err, sizeof err) == 0, "changed");
    char got[65];
    const int fd = open(dst, O_RDONLY);
    CHECK(fd >= 0 && read(fd, got, sizeof got) == sizeof data, "the copy has its size");
    if (fd >= 0) close(fd);
    CHECK(!memcmp(got + 8, "\xff\xff\xff\xff", 4), "the level is below every message's");
    CHECK(!memcmp(got + 20, "\x1f\x20\x03\xd5", 4), "the call is a NOP");
    memcpy(got + 8, data + 8, 4);
    memcpy(got + 20, data + 20, 4);
    CHECK(!memcmp(got, data, sizeof data), "and nothing else is changed");
    const driver_word_t other[] = { { 8, 1, 0 }, { 20, 2, 0 } }, one[] = { { 8, 1, 0 } }, past[] = { { 8, 1, 0 }, { sizeof data - 2, 0, 0 } };
    CHECK(driver_patch(src, dst, sizeof data, other, 2, err, sizeof err) && access(dst, F_OK), "another word: refused");
    CHECK(driver_patch(src, dst, sizeof data - 1, one, 1, err, sizeof err), "a longer file: refused");
    CHECK(driver_patch(src, dst, sizeof data + 1, one, 1, err, sizeof err), "a shorter file: refused");
    CHECK(driver_patch(src, dst, sizeof data, past, 2, err, sizeof err), "an offset past the end: refused");
}

/* What the goggles send: SET_PTR as ExpressLRS's head trackers build it (tools/elrs_backpack.py of g3-elrs-headtracker,
 * from Backpack's src/module_base.cpp), the ask for the radio's cached state, and the ESP-NOW frame around them */
static void head_tracking(void) {
    static const struct { float yaw, pitch, roll; uint8_t want[15]; } v[] = {
        { 0, 0, 0, { 0x24, 0x58, 0x3c, 0x00, 0x83, 0x03, 0x06, 0x00, 0xdf, 0x03, 0xdf, 0x03, 0xdf, 0x03, 0x33 } },
        { 10, -5, 0, { 0x24, 0x58, 0x3c, 0x00, 0x83, 0x03, 0x06, 0x00, 0xb3, 0x03, 0xdf, 0x03, 0xc9, 0x03, 0x45 } },
        { -90, 45, -30, { 0x24, 0x58, 0x3c, 0x00, 0x83, 0x03, 0x06, 0x00, 0x6f, 0x05, 0x5a, 0x03, 0xa7, 0x04, 0x8a } },
        { 179.5f, -180, 12.25f, { 0x24, 0x58, 0x3c, 0x00, 0x83, 0x03, 0x06, 0x00, 0xc1, 0x00, 0x15, 0x04, 0xbf, 0x00, 0x46 } },
        { -0.5f, 0.25f, -0.75f, { 0x24, 0x58, 0x3c, 0x00, 0x83, 0x03, 0x06, 0x00, 0xe1, 0x03, 0xdc, 0x03, 0xe0, 0x03, 0xd0 } },
    };
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        uint8_t got[16];
        CHECK(ptr_packet(got, v[i].yaw, v[i].pitch, v[i].roll) == 15 && !memcmp(got, v[i].want, 15), "SET_PTR as ExpressLRS sends it");
    }
    uint8_t a[16], b[16];
    ptr_packet(a, 190, 0, 0);
    ptr_packet(b, -170, 0, 0);
    CHECK(!memcmp(a, b, 15), "past half a turn, the other side");
    CHECK(ptr_wrap(-540) == 180 || ptr_wrap(-540) == -180, "wrapped");

    /* the radio's HT switch, as its backpack says it */
    msg_stream_t s = { .n = 0 };
    msg_t_ m;
    uint8_t p[16];
    const uint8_t on = 1, off = 0;
    CHECK(feed(&s, p, packet(p, MSP_ELRS_SET_HEAD_TRACKING, &on, 1), &m) == 1 && m.kind == MSG_HEAD_TRACKING && m.enabled == 1, "HT on");
    CHECK(feed(&s, p, packet(p, MSP_ELRS_SET_HEAD_TRACKING, &off, 1), &m) == 1 && m.kind == MSG_HEAD_TRACKING && m.enabled == 0, "HT off");
    msg_t_ m2 = m;
    m2.enabled = 1;
    CHECK(!msg_same(&m, &m2), "on and off differ");

    /* what we send reads back as sent */
    const uint8_t zero = 0;
    const size_t n = msg_command(p, MSP_ELRS_REQU_VTX_PKT, &zero, 1);
    CHECK(n == 10 && feed(&s, p, n, &m) == 1 && m.function == MSP_ELRS_REQU_VTX_PKT, "the ask for the cached state");

    /* in a frame from the UID, to everyone, read back by the receiving side */
    static const uint8_t everyone[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t f[RING_FRAME];
    const size_t len = espnow_frame(f, sizeof f, everyone, UID_TEST, v[1].want, 15);
    const uint8_t *body;
    size_t size;
    CHECK(len == 32 + 7 + 15 && espnow_body(f, len, UID_TEST, &body, &size) && size == 15 && !memcmp(body, v[1].want, 15), "an ESP-NOW frame");
    CHECK(!memcmp(f + 16, UID_TEST, 6), "the BSSID is the UID: cfg80211 lets it out of our AP");
    CHECK(espnow_frame(f, 40, everyone, UID_TEST, v[1].want, 15) == 0, "too small a buffer: nothing");
}

/* Settings from before the Analog FPV choice: tinkerglass writes only the keys a save names, so "analog" is absent */
static void settings(const char *dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/backpack.conf", dir);
    static const struct { const char *text, *key; int want; } cases[] = {
        { "", "record", 1 },                                            /* nothing set: All */
        { "bind_phrase=x\nrecord=0\nchannel=1\nosd=1\n", "record", 0 }, /* REC was off: it stays off */
        { "bind_phrase=x\nrecord=0\nchannel=1\nosd=1\n", "channel", 1 },
        { "osd=0\n", "osd", 0 },
        { "osd=0\n", "record", 1 },
        { "record=1\nchannel=1\nosd=1\n", "record", 1 },
        { "analog=Off\nrecord=1\n", "record", 0 },
        { "analog=All\nrecord=0\n", "record", 1 },                     /* chosen: the old switch no longer counts */
        { "analog=Custom\nrecord=0\nchannel=1\n", "record", 0 },
        { "analog=Custom\nrecord=0\nchannel=1\n", "channel", 1 },
        { "analog=Custom\n", "osd", 1 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        FILE *f = fopen(path, "w");
        CHECK(f != NULL, "settings file");
        if (!f) return;
        fputs(cases[i].text, f);
        fclose(f);
        char what[96];
        snprintf(what, sizeof what, "settings case %zu", i);
        CHECK(config_from_radio(path, cases[i].key) == cases[i].want, what);
    }
    char v[16];
    config_get(path, "bind_phrase", "none", v, sizeof v);
    CHECK(!strcmp(v, "none"), "an absent key gives the default");
    unlink(path);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    parsing();
    espnow();
    acting(argv[1]);
    radio_rec();
    osd_messages(argv[1]);
    sharing(argv[1]);
    patching(argv[1]);
    ringing();
    head_tracking();
    settings(argv[1]);
    return failed;
}
