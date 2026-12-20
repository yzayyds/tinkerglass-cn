// SPDX-License-Identifier: AGPL-3.0-or-later
/* A copy of the Analog mod's view/osd_file.h, which is the reference: the file format both mods map has to stay the same
 * on both sides (OSD_MAGIC, the grid, the sequence), so change them together.
 *
 * A grid of text another mod leaves in analog's data directory (TG_ANALOG_OSD_FILE) for the picture to show over
 * itself (overlay.c). Both map the file, so the picture reads it without a call, and the flash is written when the
 * kernel gets round to it, not at each change. The sequence is odd while the text is being written. */
#ifndef TG_ANALOG_OSD_FILE_H
#define TG_ANALOG_OSD_FILE_H
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define OSD_ROWS 18                     /* the grid of HD goggles' OSD */
#define OSD_COLS 50
#define OSD_MAGIC 0x3144534fu           /* "OSD1" */

typedef struct {
    uint32_t magic, seq;
    char cell[OSD_ROWS][OSD_COLS];      /* printable ASCII; anything else shows nothing */
} osd_file_t;

/* Creates it when missing, never shrinks or replaces it: whoever mapped it first keeps seeing it. NULL: cannot */
static inline osd_file_t *osd_file_map(const char *path) {
    const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    struct stat st;
    void *m = MAP_FAILED;
    if (fstat(fd, &st) == 0 && (st.st_size >= (off_t)sizeof(osd_file_t) || ftruncate(fd, sizeof(osd_file_t)) == 0))
        m = mmap(NULL, sizeof(osd_file_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return m == MAP_FAILED ? NULL : m;
}

/* One writer at a time */
static inline void osd_file_write(osd_file_t *f, const char cell[OSD_ROWS][OSD_COLS]) {
    const uint32_t odd = __atomic_load_n(&f->seq, __ATOMIC_RELAXED) | 1u;       /* a writer may have died halfway */
    __atomic_store_n(&f->seq, odd, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(f->cell, cell, sizeof f->cell);
    f->magic = OSD_MAGIC;
    __atomic_store_n(&f->seq, odd + 1u, __ATOMIC_RELEASE);
}

/* 1: a text other than the one of *seen, in cell; *seen is then its sequence. 0: nothing new, or being written */
static inline int osd_file_read(const osd_file_t *f, uint32_t *seen, char cell[OSD_ROWS][OSD_COLS]) {
    const uint32_t seq = __atomic_load_n(&f->seq, __ATOMIC_ACQUIRE);
    if (seq == *seen || (seq & 1u) || f->magic != OSD_MAGIC) return 0;
    char copy[OSD_ROWS][OSD_COLS];
    memcpy(copy, f->cell, sizeof copy);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&f->seq, __ATOMIC_RELAXED) != seq) return 0;
    memcpy(cell, copy, sizeof copy);
    *seen = seq;
    return 1;
}
#endif
