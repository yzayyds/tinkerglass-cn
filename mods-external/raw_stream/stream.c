/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "stream.h"
#include "mpegts.h"
#include "tg_raw_stream_contract.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLIENTS 4
#define SOURCES 4
#define SOURCE_IDLE_US 1500000
#define WAIT_FOR_KEY_US 1000000
#define MAX_PENDING_US 400000
#define MAX_AU_OUT (RAW_MAX_AU + (64u << 10))
#define MAX_TS TS_CAPACITY(MAX_AU_OUT + PS_CAP * PS_COUNT)

struct source {
    uintptr_t decoder;
    uint64_t seen;
    unsigned dropped;
    bool params_pending;
    bool have_picture;
    unsigned native_blocks;
    struct video video;
};

struct client {
    int fd;
    uint64_t connected, origin, last_pts, last_tables, backlog_at;
    struct mpegts mux;
    uint8_t *pending;
    size_t first, end, cap;
};

struct stream {
    int listener;
    int active;
    bool fix_hevc;
    enum stream_format format;
    uint64_t last_picture;
    struct source sources[SOURCES];
    struct client clients[CLIENTS];
    uint8_t *out, *fixed, *scratch;
    FILE *log;
};

void stream_set_log(struct stream *s, const char *path) {
    if (s->log) fclose(s->log);
    s->log = fopen(path, "we");
}

static void stream_log(struct stream *s, const char *format, ...) {
    if (!s->log) return;
    fprintf(s->log, "%llu ", (unsigned long long)raw_time_us());
    va_list args;
    va_start(args, format);
    vfprintf(s->log, format, args);
    va_end(args);
    fputc('\n', s->log);
    fflush(s->log);
}

static void close_client(struct client *c) {
    if (c->fd >= 0) close(c->fd);
    free(c->pending);
    *c = (struct client){.fd = -1};
}

void stream_close(struct stream *s) {
    if (!s) return;
    for (unsigned i = 0; i < CLIENTS; i++) close_client(&s->clients[i]);
    if (s->listener >= 0) close(s->listener);
    free(s->out);
    free(s->fixed);
    free(s->scratch);
    if (s->log) fclose(s->log);
    free(s);
}

struct stream *stream_open(const char *ip, bool fix_hevc, enum stream_format format) {
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(TG_RAW_STREAM_PORT)};
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        errno = EINVAL;
        return NULL;
    }
    struct stream *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->listener = -1;
    s->active = -1;
    s->fix_hevc = fix_hevc;
    s->format = format;
    for (unsigned i = 0; i < CLIENTS; i++) s->clients[i].fd = -1;
    s->out = malloc(format == STREAM_MPEGTS ? MAX_TS : MAX_AU_OUT + PS_CAP * PS_COUNT);
    if (fix_hevc) {
        s->fixed = malloc(MAX_AU_OUT);
        s->scratch = malloc(RAW_MAX_AU);
    }
    if (!s->out || (fix_hevc && (!s->fixed || !s->scratch))) goto fail;
    s->listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (s->listener < 0) goto fail;
    int one = 1;
    if (setsockopt(s->listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 ||
        bind(s->listener, (const struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(s->listener, CLIENTS) < 0) goto fail;
    return s;
fail:
    {
        int saved = errno;
        stream_close(s);
        errno = saved;
        return NULL;
    }
}

/* Try a nonblocking write to a player. Queue only the unsent tail. */
static bool send_some(int fd, const uint8_t *data, size_t len, size_t *sent) {
    ssize_t n = send(fd, data, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n >= 0) {
        *sent = (size_t)n;
        return true;
    }
    *sent = 0;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static bool flush_client(struct client *c, uint64_t now) {
    if (c->first == c->end) return true;
    if (now - c->backlog_at > MAX_PENDING_US) return false;
    size_t sent;
    if (!send_some(c->fd, c->pending + c->first, c->end - c->first, &sent)) return false;
    c->first += sent;
    if (c->first == c->end) c->first = c->end = c->backlog_at = 0;
    return true;
}

static bool queue_client(struct client *c, const uint8_t *data, size_t len, uint64_t now) {
    if (!flush_client(c, now)) return false;
    if (!c->end) {
        size_t sent;
        if (!send_some(c->fd, data, len, &sent)) return false;
        data += sent;
        len -= sent;
        if (!len) return true;
        c->backlog_at = now;
    }
    if (c->cap - c->end < len && c->first) {
        memmove(c->pending, c->pending + c->first, c->end - c->first);
        c->end -= c->first;
        c->first = 0;
    }
    if (len > MAX_TS - c->end) return false;
    if (c->cap - c->end < len) {
        size_t required = c->end + len;
        size_t cap = (required + 65535) & ~(size_t)65535;
        if (cap > MAX_TS) cap = MAX_TS;
        uint8_t *p = realloc(c->pending, cap);
        if (!p) return false;
        c->pending = p;
        c->cap = cap;
    }
    memcpy(c->pending + c->end, data, len);
    c->end += len;
    return true;
}

static void sockets_step(struct stream *s, uint64_t now) {
    for (unsigned i = 0; i < CLIENTS; i++) {
        struct client *c = &s->clients[i];
        if (c->fd < 0) continue;
        struct pollfd p = {.fd = c->fd, .events = POLLIN | POLLRDHUP};
        if (poll(&p, 1, 0) > 0) {
            if (p.revents & (POLLERR | POLLHUP | POLLRDHUP | POLLNVAL)) {
                stream_log(s, "client %d disconnected (poll=%x)", c->fd, (unsigned)p.revents);
                close_client(c);
                continue;
            }
            if (p.revents & POLLIN) {
                /* The video socket is output-only. Some readers send a
                 * probe; consume it without disturbing the video stream. */
                uint8_t ignored[512];
                ssize_t n = recv(c->fd, ignored, sizeof ignored, MSG_DONTWAIT);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    stream_log(s, "client %d closed input", c->fd);
                    close_client(c);
                    continue;
                }
            }
        }
        if (!flush_client(c, now)) {
            stream_log(s, "client %d could not drain %zu bytes", c->fd, c->end - c->first);
            close_client(c);
        }
    }
    for (unsigned requests = 0; requests < CLIENTS; requests++) {
        int fd = accept4(s->listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return;
        unsigned i = 0;
        while (i < CLIENTS && s->clients[i].fd >= 0) i++;
        if (i == CLIENTS) {
            close(fd);
            continue;
        }
        int one = 1, buf = 384 << 10;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf);
        s->clients[i] = (struct client){.fd = fd, .connected = now};
        stream_log(s, "client %d connected", fd);
    }
}

static void reset_clients(struct stream *s, const char *reason) {
    for (unsigned i = 0; i < CLIENTS; i++) {
        if (!s->clients[i].origin) continue;
        stream_log(s, "client %d reset: %s", s->clients[i].fd, reason);
        close_client(&s->clients[i]);
    }
}

static unsigned source_slot(struct stream *s, uintptr_t decoder) {
    unsigned oldest = 0;
    for (unsigned i = 0; i < SOURCES; i++) {
        if (s->sources[i].decoder == decoder) return i;
        if (s->sources[i].seen < s->sources[oldest].seen) oldest = i;
    }
    if (s->active == (int)oldest) {
        reset_clients(s, "decoder slot replaced");
        s->active = -1;
    }
    s->sources[oldest] = (struct source){.decoder = decoder};
    return oldest;
}

static size_t output_picture(struct stream *s, struct client *c, enum codec codec,
                             uint64_t pts, bool joining, bool key,
                             const uint8_t *prefix, size_t prefix_len,
                             const uint8_t *data, size_t length) {
    if (s->format == STREAM_ANNEXB) {
        memcpy(s->out, prefix, prefix_len);
        memcpy(s->out + prefix_len, data, length);
        return prefix_len + length;
    }

    size_t used = 0;
    if (joining || pts - c->last_tables >= 18000) {
        used = ts_tables(&c->mux, codec, s->out);
        c->last_tables = pts;
    }
    return used + ts_picture(&c->mux, pts, key, prefix, prefix_len, data, length, s->out + used);
}

static void received(struct stream *s, const struct raw_frame *f, uint64_t now) {
    if (!f->len || f->len > RAW_MAX_AU || !f->decoder) return;
    unsigned slot = source_slot(s, f->decoder);
    struct source *src = &s->sources[slot];
    src->seen = f->time_us;
    /* A queued picture carries the loss count from its own capture, so a
     * reconnect happens at the gap even when earlier pictures are still queued. */
    if (s->active == (int)slot && src->dropped != f->dropped) {
        stream_log(s, "source lost %u access units", f->dropped - src->dropped);
        reset_clients(s, "capture loss");
    }
    src->dropped = f->dropped;
    enum codec prior = src->video.codec;
    struct picture pic = video_scan(&src->video, f->data, f->len, s->fix_hevc);
    bool native_hevc = src->video.codec == HEVC && s->format == STREAM_ANNEXB && !s->fix_hevc;
    src->params_pending |= pic.changed;
    if (src->video.codec != prior) src->have_picture = false;
    if (s->active == (int)slot && (src->video.codec != prior || (!native_hevc && pic.incompatible))) {
        reset_clients(s, "incompatible parameters or codec");
        src->video.poc = 0;
    }
    if (!native_hevc && (!pic.vcl || !video_ready(&src->video))) return;
    if (s->active != (int)slot) {
        if (s->active >= 0 && src->video.area <= s->sources[s->active].video.area) return;
        reset_clients(s, "decoder changed");
        s->active = (int)slot;
        stream_log(s, "active decoder %u, codec %d", slot, src->video.codec);
    }
    s->last_picture = f->time_us;
    src->have_picture |= pic.vcl;
    if (native_hevc) {
        /* The diagnostic path exposes every captured block exactly as DJI
         * passed it to wl_codec_vdec_recv_dump, including non-VCL blocks. */
        if (src->native_blocks++ < 24)
            stream_log(s, "native HEVC block %u length=%u time=%llu vcl=%d key=%d",
                       src->native_blocks, f->len, (unsigned long long)f->time_us, pic.vcl, pic.key);
        for (unsigned i = 0; i < CLIENTS; i++) {
            struct client *c = &s->clients[i];
            if (c->fd < 0) continue;
            if (!c->origin) c->origin = f->time_us;
            if (!queue_client(c, f->data, f->len, now)) {
                stream_log(s, "client %d native queue failed", c->fd);
                close_client(c);
            }
        }
        return;
    }
    const uint8_t *data = f->data;
    size_t length = f->len;
    if (src->video.codec == HEVC && s->fix_hevc) {
        size_t fixed = video_hevc_fix(&src->video, data, length, s->fixed, MAX_AU_OUT,
                                      s->scratch);
        if (fixed) {
            if (fixed + 4096 < length)
                stream_log(s, "HEVC duplicate slice group removed (%zu -> %zu bytes)", length, fixed);
            data = s->fixed;
            length = fixed;
        }
    }
    uint8_t prefix[PS_CAP * PS_COUNT];
    bool repaired_hevc = src->video.codec == HEVC && s->fix_hevc;
    size_t prefix_len = video_prefix(&src->video, repaired_hevc ? pic.present_sets : 0, prefix);
    for (unsigned i = 0; i < CLIENTS; i++) {
        struct client *c = &s->clients[i];
        if (c->fd < 0) continue;
        bool joining = !c->origin;
        if (joining) {
            if (s->format == STREAM_MPEGTS && !pic.key && !pic.recovery &&
                now - c->connected < WAIT_FOR_KEY_US) continue;
            c->origin = f->time_us;
        }
        uint64_t delta = f->time_us > c->origin ? f->time_us - c->origin : 0;
        uint64_t pts = delta * 9 / 100 + 90000;
        if (pts <= c->last_pts) pts = c->last_pts + 1;
        c->last_pts = pts;
        size_t used = output_picture(s, c, src->video.codec, pts, joining, pic.key,
                                     prefix, joining || pic.key || src->params_pending ? prefix_len : 0,
                                     data, length);
        bool sent = queue_client(c, s->out, used, now);
        /* A no-buffer Annex B reader can consume its first IDR while it
         * probes. An identical complete picture provides the reference
         * again without fabricating it or dropping dependent frames. */
        if (sent && repaired_hevc && joining && pic.key && s->format == STREAM_ANNEXB && used <= MAX_TS / 2)
            sent = queue_client(c, s->out, used, now);
        if (!sent) {
            stream_log(s, "client %d send queue failed (%zu bytes pending)", c->fd, c->end - c->first);
            close_client(c);
        }
    }
    src->params_pending = false;
}

enum codec stream_step(struct stream *s, struct raw_ring *ring) {
    uint64_t now = raw_time_us();
    sockets_step(s, now);
    if (s->active >= 0 && now - s->last_picture > SOURCE_IDLE_US) {
        reset_clients(s, "source idle");
        s->active = -1;
    }
    unsigned read_at = atomic_load_explicit(&ring->read_at, memory_order_relaxed);
    unsigned end = atomic_load_explicit(&ring->write_at, memory_order_acquire);
    while (read_at != end) {
        const struct raw_frame *f = &ring->frames[read_at % RAW_FRAMES];
        received(s, f, now);
        atomic_store_explicit(&ring->read_at, ++read_at, memory_order_release);
    }
    return s->active < 0 || !s->sources[s->active].have_picture ? UNKNOWN : s->sources[s->active].video.codec;
}
