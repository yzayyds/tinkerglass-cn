/* Host driver for src/clock.c: the date payload, duss_shell's answers, NTP replies and an NTP server that never answers. */
#define CLOCK_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../src/clock.c"

static void hex(const char *name, const uint8_t *p, size_t n) {
    printf("%s=", name);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    putchar('\n');
}

static const char *duss(const char *len, const char *data, const char *count) {
    static char text[256], err[ERR_MAX];
    snprintf(text, sizeof text, "resp_msg: peer_host 0x1c01, resp_len %s, resp_data:\n%s \nfailed count: %s v3_flag:0 \n", len, data, count);
    return duss_result(text, err) == 0 ? "ok" : err;
}

/* A reply to req with the given mode, stratum and transmit seconds; the fraction is one half. */
static const char *ntp(const uint8_t req[48], int mode, int stratum, uint32_t sec, int echo, long long *epoch) {
    static char err[ERR_MAX];
    uint8_t r[48] = { (uint8_t)(4 << 3 | mode), (uint8_t)stratum };
    if (echo) memcpy(r + 24, req + 40, 8);
    for (int i = 0; i < 4; i++) r[40 + i] = (uint8_t)(sec >> (24 - 8 * i));
    r[44] = 0x80;
    return ntp_reply(req, r, sizeof r, epoch, err) == 0 ? "ok" : err;
}

int main(void) {
    uint8_t pl[9], req[48] = { 0 };
    char err[ERR_MAX], shown[48];
    long long epoch = 0;

    payload(1797449919, -360, pl, err);
    hex("payload", pl, sizeof pl);
    payload(1797449919, 330, pl, err);
    hex("payload_positive", pl, sizeof pl);
    printf("bad_year=%d bad_offset=%d before_1970=%d\n", payload(4102444800, 0, pl, err), payload(1797449919, 900, pl, err),
           payload(0, -60, pl, err));
    printf("whole_hours=%lld,%lld,%lld\n", whole_hours(330), whole_hours(-210), whole_hours(60));
    format_time(1797449919, -360, shown, sizeof shown);
    printf("shown=%s\n", shown);

    const char *epochs[] = { "1797449919", "1797449919.5", "1797449919.123", "1.", ".5", "1.2345", "1.x", "-1", "", "x" };
    printf("epoch_ms=");
    for (size_t i = 0; i < sizeof epochs / sizeof *epochs; i++) {
        long long ms = -1;
        printf("%s%lld", i ? "," : "", epoch_ms_of(epochs[i], &ms) ? ms : -1);
    }
    putchar('\n');

    printf("duss=%s\n", duss("1", "00", "0/1"));
    printf("duss=%s\n", duss("1", "01", "0/1"));
    printf("duss=%s\n", duss("1", "00", "1/1"));
    printf("duss=%s\n", duss("2", "00", "0/1"));

    memcpy(req + 40, "\x01\x02\x03\x04\x00\x00\x00\x00", 8);
    const char *r = ntp(req, 4, 2, 1797449919u + 2208988800u, 1, &epoch);
    printf("ntp=%s,%lld\n", r, epoch);
    r = ntp(req, 4, 2, 123010304u, 1, &epoch);
    printf("ntp_2040=%s,%lld\n", r, epoch);
    printf("ntp_mode=%s\n", ntp(req, 3, 2, 1, 1, &epoch));
    printf("ntp_stratum=%s\n", ntp(req, 4, 0, 1, 1, &epoch));
    printf("ntp_echo=%s\n", ntp(req, 4, 2, 1, 0, &epoch));
    printf("ntp_empty=%s\n", ntp(req, 4, 2, 0, 1, &epoch));

    int silent = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t alen = sizeof a;
    bind(silent, (struct sockaddr *)&a, sizeof a);
    getsockname(silent, (struct sockaddr *)&a, &alen);
    ntp_port = ntohs(a.sin_port);
    ntp_query("127.0.0.1", &epoch, err);
    printf("ntp_silent=%s\n", err);
    return 0;
}
