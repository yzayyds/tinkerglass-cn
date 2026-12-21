/*
 * Where this mod's programs are installed, which differs between goggles models.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef DVRAUDIO_PLATFORM_H
#define DVRAUDIO_PLATFORM_H
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tg.h"
#include "tg_contract.h"
#include "tg_sym.h"

typedef struct { const void *addr; char path[512]; } pf_self;

static inline int pf_self_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    pf_self *s = data;
    for (unsigned i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        const uintptr_t at = (uintptr_t)info->dlpi_addr + p->p_vaddr;
        if (p->p_type == PT_LOAD && (uintptr_t)s->addr >= at && (uintptr_t)s->addr < at + p->p_memsz) {
            snprintf(s->path, sizeof s->path, "%s", info->dlpi_name ? info->dlpi_name : "");
            return 1;
        }
    }
    return 0;
}

/* Goggles 3: <files>/bin/<name>. Goggles N3: /vendor/tg_<id>_<name>, next to this preload. */
static inline int pf_program(const char *files, const char *id, const char *name, char *out, size_t n) {
    if (files && *files && (size_t)snprintf(out, n, "%s/bin/%s", files, name) < n && access(out, X_OK) == 0) return 0;
    pf_self s = { (const void *)pf_program, "" };
    dl_iterate_phdr(pf_self_cb, &s);
    const char *slash = strrchr(s.path, '/');
    if (slash && (size_t)snprintf(out, n, "%.*s/tg_%s_%s", (int)(slash - s.path), s.path, id, name) < n &&
        access(out, X_OK) == 0) return 0;
    return -1;
}

#endif
