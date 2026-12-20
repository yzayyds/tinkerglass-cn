// SPDX-License-Identifier: AGPL-3.0-or-later
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "config.h"

void config_get(const char *path, const char *key, const char *def, char *out, size_t n) {
    char text[4096] = { 0 };
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        const ssize_t k = read(fd, text, sizeof text - 1);
        text[k > 0 ? k : 0] = 0;
        close(fd);
    }
    snprintf(out, n, "%s", def);
    const size_t kl = strlen(key);
    for (const char *l = text; *l; ) {
        const size_t len = strcspn(l, "\r\n");
        if (len > kl && !strncmp(l, key, kl) && l[kl] == '=') {
            snprintf(out, n, "%.*s", (int)(len - kl - 1), l + kl + 1);
            return;
        }
        l += len;
        l += strspn(l, "\r\n");
    }
}

int config_on(const char *path, const char *key) {
    char v[8];
    config_get(path, key, "1", v, sizeof v);
    return v[0] == '1';
}

int config_from_radio(const char *path, const char *key) {
    char v[16], old[4];
    config_get(path, "analog", "", v, sizeof v);
    if (!*v) {
        static const char *const keys[] = { "channel", "record", "osd" };
        snprintf(v, sizeof v, "All");
        for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
            config_get(path, keys[i], "", old, sizeof old);
            if (old[0] == '0') snprintf(v, sizeof v, "Custom");
        }
    }
    return !strcmp(v, "Off") ? 0 : !strcmp(v, "Custom") ? config_on(path, key) : 1;
}
