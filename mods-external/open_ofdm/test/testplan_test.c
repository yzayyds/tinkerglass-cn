/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The test plan of "Next test" (testplan.h): reading the file, stepping through it, its end, keys the mod does not
 * have, broken files:
 *   cc -std=gnu11 -Wall -Wextra test/testplan_test.c -o /tmp/testplan_test && /tmp/testplan_test */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../testplan.h"
#include "../view/dev_conf.h"

/* a few of mod.json's settings, as tgc_cfg_normalize takes them */
static const char *const KEYS[][8] = {
    { "engine", "E3T", "DSP", "DSP 4 antennas", "DSP 4 antennas (upstream)", NULL },
    { "rx", "Flown", "v3", "v4", NULL },
    { "weights", "Off", "On", "Faster", "On + corrected", "Faster + corrected", "Steadier", NULL },
    { "broken", "Show", "Soften", "Hide", "Soften + hide", "Hide rows", NULL },
    { "dc_frame", "#bool", NULL },
};

static int check(const char *key, const char *val, void *ctx) {
    (void)ctx;
    for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
        if (strcmp(KEYS[k][0], key)) continue;
        if (!strcmp(KEYS[k][1], "#bool")) return tp_flag(val) >= 0 ? TP_OK : TP_BAD_VALUE;
        for (int i = 1; KEYS[k][i]; i++) if (!strcmp(KEYS[k][i], val)) return TP_OK;
        return TP_BAD_VALUE;
    }
    return TP_UNKNOWN;
}

/* a pretended config file: key=value pairs, as tgc_cfg_set keeps the others */
typedef struct { char k[8][TP_KEY], v[8][TP_VAL]; int n; } conf_t;
static const char *conf_get(const conf_t *c, const char *k) {
    for (int i = 0; i < c->n; i++) if (!strcmp(c->k[i], k)) return c->v[i];
    return "";
}
static void conf_set(conf_t *c, int n, const char *const *k, const char *const *v) {
    for (int j = 0; j < n; j++) {
        int i = 0;
        while (i < c->n && strcmp(c->k[i], k[j])) i++;
        if (i == c->n) c->n++;
        snprintf(c->k[i], sizeof c->k[i], "%s", k[j]);
        snprintf(c->v[i], sizeof c->v[i], "%s", v[j]);
    }
}

static tp_plan plan;

static void broken(const char *text, const char *want) {
    char err[96];
    assert(tp_parse(text, &plan, err, sizeof err) == -1);
    if (!strstr(err, want)) { fprintf(stderr, "error \"%s\", wanted \"%s\"\n", err, want); assert(0); }
}

int main(void) {
    char err[96], line[1024], skipped[512];
    const char *keys[TP_MAX_KV], *vals[TP_MAX_KV];

    /* a plan with all there is: comments, CRLF, spaces, a name from the brackets, a key twice, an unknown key */
    const char *text =
        "# first round\r\n"
        "\r\n"
        "[1] E3T Flown\r\n"
        "engine=E3T\r\n"
        "  rx = Flown  \r\n"
        "[2]   DSP 4 Faster  \n"
        "engine=DSP 4 antennas\n"
        "weights=On\n"
        "weights=Faster\n"
        "; the radio's log, for later\n"
        "rx_logg=1\n"
        "[Broken hidden]\n"
        "broken=Soften + hide\n"
        "dc_frame=off\n"
        "[4]\n"
        "[5] typo\n"
        "weights=Fastr\n"
        "engine=DSP";
    assert(tp_parse(text, &plan, err, sizeof err) == 0);
    assert(plan.n == 5);
    assert(!strcmp(plan.b[0].name, "E3T Flown") && plan.b[0].nkv == 2);
    assert(!strcmp(plan.b[0].kv[1].key, "rx") && !strcmp(plan.b[0].kv[1].val, "Flown"));
    assert(!strcmp(plan.b[1].name, "DSP 4 Faster") && plan.b[1].nkv == 3);
    assert(!strcmp(plan.b[1].kv[1].val, "Faster"));                     /* the last one of a key named twice */
    assert(!strcmp(plan.b[2].name, "Broken hidden") && !strcmp(plan.b[2].kv[0].val, "Soften + hide"));
    assert(!strcmp(plan.b[3].name, "4") && plan.b[3].nkv == 0);         /* the brackets name it; no settings */
    assert(!strcmp(plan.b[4].kv[1].val, "DSP"));                        /* the last line without a newline */

    /* unknown keys and values are skipped, the others taken */
    int n = tp_split(&plan.b[1], check, NULL, keys, vals, skipped, sizeof skipped);
    assert(n == 2 && !strcmp(keys[0], "engine") && !strcmp(vals[1], "Faster"));
    assert(!strcmp(skipped, "rx_logg=1 (unknown setting)"));
    tp_log_line(line, sizeof line, 1, &plan, keys, vals, n, skipped);
    assert(!strcmp(line, "open_ofdm: TEST 2/5 \"DSP 4 Faster\" engine=DSP 4 antennas weights=Faster SKIPPED rx_logg=1 (unknown setting)"));
    n = tp_split(&plan.b[4], check, NULL, keys, vals, skipped, sizeof skipped);
    assert(n == 1 && !strcmp(skipped, "weights=Fastr (not a value of it)"));
    n = tp_split(&plan.b[0], check, NULL, keys, vals, skipped, sizeof skipped);
    tp_log_line(line, sizeof line, 0, &plan, keys, vals, n, skipped);
    assert(!strcmp(line, "open_ofdm: TEST 1/5 \"E3T Flown\" engine=E3T rx=Flown"));

    /* through the plan as the presses go: each block once, settings it does not name stay, then the end */
    conf_t conf = { .n = 0 };
    const char *k0[] = { "osd", "weights" }, *v0[] = { "1", "On" };
    conf_set(&conf, 2, k0, v0);
    char pos[64] = "";
    for (int press = 0; press < 8; press++) {
        const int done = tp_pos_read(pos, plan.sig, plan.n);
        const int idx = tp_next(&plan, done, 0);
        if (press < plan.n) assert(idx == press);
        else { assert(idx == -1); continue; }                          /* TESTS DONE, nothing more */
        n = tp_split(&plan.b[idx], check, NULL, keys, vals, skipped, sizeof skipped);
        conf_set(&conf, n, keys, vals);
        tp_pos_format(pos, sizeof pos, idx + 1, plan.sig);
        if (idx == 0) assert(!strcmp(conf_get(&conf, "weights"), "On") && !strcmp(conf_get(&conf, "engine"), "E3T"));
        if (idx == 1) assert(!strcmp(conf_get(&conf, "weights"), "Faster") && !strcmp(conf_get(&conf, "rx"), "Flown"));
        if (idx == 2) assert(!strcmp(conf_get(&conf, "engine"), "DSP 4 antennas") && !strcmp(conf_get(&conf, "broken"), "Soften + hide"));
    }
    assert(!strcmp(conf_get(&conf, "osd"), "1"));                       /* never named: as it was */
    assert(!strcmp(conf_get(&conf, "weights"), "Faster"));              /* the typo in 5 changed nothing */
    assert(!strcmp(conf_get(&conf, "engine"), "DSP"));
    assert(tp_pos_read(pos, plan.sig, plan.n) == 5);
    assert(tp_next(&plan, 5, 1) == 0);                                  /* Restart tests */

    /* the position: another plan starts at its first test, nonsense too, more than there are is the end */
    assert(tp_pos_read(pos, plan.sig ^ 1u, plan.n) == 0);
    assert(tp_pos_read("", plan.sig, plan.n) == 0);
    assert(tp_pos_read(NULL, plan.sig, plan.n) == 0);
    assert(tp_pos_read("done=x\n", plan.sig, plan.n) == 0);
    tp_pos_format(pos, sizeof pos, 99, plan.sig);
    assert(tp_pos_read(pos, plan.sig, plan.n) == 5 && tp_next(&plan, 5, 0) == -1);
    tp_pos_format(pos, sizeof pos, -3, plan.sig);
    assert(tp_pos_read(pos, plan.sig, plan.n) == 0);
    assert(tp_sig("a") != tp_sig("b"));

    /* broken files: nothing of them is used */
    broken("", "no [test]");
    broken("# only a comment\n\n", "no [test]");
    broken("engine=E3T\n[1] a\n", "line 1: engine before the first [test]");
    broken("show_name=off\n[1] a\n", "line 1: show_name before");
    broken("[1] a\nengine E3T\n", "line 2: neither");
    broken("[1 a\nengine=E3T\n", "line 1: no ]");
    broken("[1] a\n=E3T\n", "line 2: bad key");
    char big[400];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    char longer[600];
    snprintf(longer, sizeof longer, "[1] a\nengine=%s\n", big);
    broken(longer, "line 2: too long");
    snprintf(longer, sizeof longer, "[1] a\nengine=%.120s\n", big);
    broken(longer, "line 2: value too long");
    snprintf(longer, sizeof longer, "[%.100s]\n", big);
    broken(longer, "line 1: name too long");
    static char many[TP_MAX_BLOCKS * 8 + 16];
    size_t u = 0;
    for (int i = 0; i <= TP_MAX_BLOCKS; i++) u += (size_t)snprintf(many + u, sizeof many - u, "[%d]\n", i + 1);
    broken(many, "more than 64 tests");
    u = (size_t)snprintf(many, sizeof many, "[1]\n");
    for (int i = 0; i <= TP_MAX_KV; i++) u += (size_t)snprintf(many + u, sizeof many - u, "k%d=1\n", i);
    broken(many, "more than 32 settings");
    char bin[] = { '[', '1', ']', '\n', 'a', 0x01, 'b', '\n', 0 };   /* bytes that are no text */
    broken(bin, "line 2: neither");

    /* keys not in the menu any more go to dev.conf (channels.c tp_step): its text set key by key */
    {
        char t[256] = "", o[256], v[64];
        assert(ofdm_dev_key("weights") && ofdm_dev_key("rx_log") && ofdm_dev_key("gain") && ofdm_dev_key("testmode"));
        assert(!ofdm_dev_key("engine") && !ofdm_dev_key("rx") && !ofdm_dev_key("broken") && !ofdm_dev_key("recording"));
        assert(ofdm_conf_set(t, "weights", "On", o, sizeof o) == 0 && !strcmp(o, "weights=On\n"));
        strcpy(t, o);
        assert(ofdm_conf_set(t, "engine", "DSP 4 antennas (upstream)", o, sizeof o) == 0);
        assert(!strcmp(o, "weights=On\nengine=DSP 4 antennas (upstream)\n"));
        strcpy(t, "# mine\r\nweights=On\r\n\ntestmode=1");
        assert(ofdm_conf_set(t, "weights", "Faster", o, sizeof o) == 0);
        assert(ofdm_conf_value(o, "weights", v, sizeof v) && !strcmp(v, "Faster"));
        assert(ofdm_conf_value(o, "testmode", v, sizeof v) && !strcmp(v, "1"));
        assert(ofdm_conf_value(o, "# mine", v, sizeof v) == 0 && strstr(o, "# mine"));
        assert(!ofdm_conf_value(o, "weight", v, sizeof v));
        assert(ofdm_conf_set(t, "weights", "Faster", o, 8) < 0);           /* too small: nothing half written */
    }
    puts("testplan_test: all passed");
    return 0;
}
