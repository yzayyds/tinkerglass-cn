/*
 * DJI's double tap, which opens and closes Real View, for core.display's `double_tap` setting.
 *
 * The tap is not a button event: the MCU reports it on the message bus (key code 10 from
 * imu:2), and UserInputManager::handleUserInput in libapp_util.so calls
 * VstManager::triggerNormalVstToggleRequest or, with the virtual liveview,
 * VirtualLvManager::triggerVirtualToggleRequestByIMU. Both calls go through the library's own
 * GOT (bind-now), so pointing those two slots at a filter catches every tap and nothing else
 * that opens Real View.
 *
 * With the setting off a tap is dropped while Real View is closed; a tap that would close it
 * still goes through, so nobody is stuck in it.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef DOUBLETAP_H
#define DOUBLETAP_H

#include <elf.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define DT_APP_UTIL "libapp_util.so"
#define DT_SYM_VST_INSTANCE "_ZN10VstManager11getInstanceEv"
#define DT_SYM_VST_STATE "_ZNK10VstManager11getVstStateEv"
#define DT_SYM_VST_TOGGLE "_ZN10VstManager29triggerNormalVstToggleRequestEv"
#define DT_SYM_VLV_TOGGLE "_ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv"

/* A tap passes when the setting allows it, or when it would close Real View. */
static inline int dt_passes(int allowed, int realview_open) { return allowed || realview_open; }

/* One GOT slot to take over: `real` receives the function the slot held. */
typedef struct {
    const char *sym;
    void *hook;
    void **real;
} dt_slot;

typedef struct {
    const char *lib;   /* matched against the end of the loaded object's path */
    dt_slot *slots;
    int nslots, patched;
} dt_patch;

/* dl_iterate_phdr callback: points the PLT slots of `lib` named in `slots` at their hooks.
 * Bionic leaves the dynamic section's addresses relative to the load base, glibc relocates them
 * in place; an address below the base is a relative one. */
static inline int dt_patch_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    dt_patch *p = data;
    const char *name = info->dlpi_name;
    size_t len = name ? strlen(name) : 0, want = strlen(p->lib);
    if (len < want || strcmp(name + len - want, p->lib) || (len > want && name[len - want - 1] != '/')) return 0;
    const ElfW(Dyn) *dyn = NULL;
    for (unsigned i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn) return 1;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rela) *jmprel = NULL;
    size_t pltrelsz = 0;
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        uintptr_t v = (uintptr_t)d->d_un.d_ptr;
        if (v && v < info->dlpi_addr) v += (uintptr_t)info->dlpi_addr;
        if (d->d_tag == DT_SYMTAB) symtab = (const ElfW(Sym) *)v;
        else if (d->d_tag == DT_STRTAB) strtab = (const char *)v;
        else if (d->d_tag == DT_JMPREL) jmprel = (const ElfW(Rela) *)v;
        else if (d->d_tag == DT_PLTRELSZ) pltrelsz = d->d_un.d_val;
    }
    if (!symtab || !strtab || !jmprel) return 1;
    uintptr_t pg = (uintptr_t)sysconf(_SC_PAGESIZE);
    for (size_t r = 0; r < pltrelsz / sizeof *jmprel; r++) {
        const char *s = strtab + symtab[ELF64_R_SYM(jmprel[r].r_info)].st_name;
        for (int k = 0; k < p->nslots; k++) {
            dt_slot *sl = &p->slots[k];
            if (strcmp(s, sl->sym)) continue;
            void **got = (void **)(info->dlpi_addr + jmprel[r].r_offset);
            void *page = (void *)((uintptr_t)got & ~(pg - 1));
            if (mprotect(page, pg, PROT_READ | PROT_WRITE)) break;
            *sl->real = *got;   /* bind-now: the resolved function */
            __atomic_store_n(got, sl->hook, __ATOMIC_SEQ_CST);
            mprotect(page, pg, PROT_READ);   /* RELRO: read-only again */
            p->patched++;
            break;
        }
    }
    return 1;
}

#endif
