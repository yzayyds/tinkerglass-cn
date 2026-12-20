/*
 * inject.c — a minimal aarch64 ptrace injector (bionic, API 28+).
 *
 * Every thread of the target is stopped with PTRACE_SEIZE + PTRACE_INTERRUPT, so
 * nothing runs while its registers are borrowed. Remote calls run on the main
 * thread: pc = the function, lr = 0, so the return faults at pc 0, which is the
 * "call finished" marker. Strings go into a page the target mmap()s for us. Then
 * every thread gets its registers back and is detached.
 *
 * Function addresses come from the target's /proc/<pid>/maps (where libc and
 * libdl are mapped) and the on-disk ELF (the symbol's offset).
 *
 * Needs ptrace on the target: the goggles' policy gives our domain none, so this
 * relies on tinkerglass sessions running SELinux permissive.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "inject.h"

#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PTRACE_SEIZE
#define PTRACE_SEIZE 0x4206
#endif
#ifndef PTRACE_INTERRUPT
#define PTRACE_INTERRUPT 0x4207
#endif
#ifndef PTRACE_GETREGSET
#define PTRACE_GETREGSET 0x4204
#endif
#ifndef PTRACE_SETREGSET
#define PTRACE_SETREGSET 0x4205
#endif
#ifndef NT_PRSTATUS
#define NT_PRSTATUS 1
#endif

#define LIBC "/system/lib64/libc.so"
#define LIBDL "/system/lib64/libdl.so"
#define STOP_MS 3000
#define CALL_MS 5000
/* A remote call still running when the caller cancels gets this long to come back: a dlopen
 * cut short keeps the target's linker lock, and its next dlopen hangs. */
#define CANCEL_GRACE_MS 300
#define PAGE 4096
#define MAX_THREADS 512

struct regs {                 /* struct user_pt_regs */
    uint64_t x[31], sp, pc, pstate;
};

struct thread {
    pid_t tid;
    int stopped;              /* in a ptrace stop right now */
    int have_saved;           /* `saved` holds its registers from before we touched it */
    struct regs saved;
};

static char *g_err;
static size_t g_errlen;
static int g_unrestored;      /* a thread may be left with borrowed registers */
static volatile sig_atomic_t *g_cancel;

void inject_set_cancel(volatile sig_atomic_t *flag) { g_cancel = flag; }
static int cancelled(void) { return g_cancel && *g_cancel; }

static void fail(const char *fmt, ...) {
    if (!g_err || !g_errlen || g_err[0]) return;   /* keep the first, it is the cause */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, g_errlen, fmt, ap);
    va_end(ap);
}

static long ms_since(const struct timespec *t0) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0->tv_sec) * 1000L + (t.tv_nsec - t0->tv_nsec) / 1000000L;
}

static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/* ---- /proc ---------------------------------------------------------------- */

static int read_small(const char *path, char *buf, size_t len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, len - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    return (int)n;
}

pid_t inject_find(const char *comm) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    pid_t best = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char p[64], b[512];
        snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        if (read_small(p, b, sizeof b) < 0) continue;
        b[strcspn(b, "\n")] = 0;
        if (strncmp(b, comm, 15)) continue;             /* the kernel keeps 15 characters */
        snprintf(p, sizeof p, "/proc/%s/stat", e->d_name);
        if (read_small(p, b, sizeof b) < 0) continue;
        const char *s = strrchr(b, ')');
        if (s && (s[2] == 'Z' || s[2] == 'X')) continue;   /* exiting: its maps are going */
        pid_t pid = (pid_t)atoi(e->d_name);
        if (pid > best) best = pid;                         /* a restarting service: the newest */
    }
    closedir(d);
    return best;
}

int inject_alive(pid_t pid, const char *comm) {
    char p[64], b[512];
    snprintf(p, sizeof p, "/proc/%d/stat", (int)pid);
    if (pid <= 0 || read_small(p, b, sizeof b) < 0) return 0;
    const char *o = strchr(b, '('), *c = strrchr(b, ')');
    if (!o || !c || c[1] != ' ' || c[2] == 'Z' || c[2] == 'X') return 0;
    size_t n = (size_t)(c - o - 1);
    return n == strnlen(comm, 15) && !strncmp(o + 1, comm, n);
}

int inject_maps_has(pid_t pid, const char *substr) {
    char p[64], line[512];
    snprintf(p, sizeof p, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(p, "re");
    if (!f) return -1;
    int found = 0;
    while (!found && fgets(line, sizeof line, f)) found = strstr(line, substr) != NULL;
    fclose(f);
    return found;
}

/* ---- symbol addresses ------------------------------------------------------ */

static int pread_all(int fd, void *buf, size_t len, off_t off) {
    return pread(fd, buf, len, off) == (ssize_t)len ? 0 : -1;
}

/* The file offset and vaddr of the executable PT_LOAD, and st_value of `name`. */
static int elf_lookup(const char *path, const char *name, uint64_t *seg_off, uint64_t *seg_vaddr, uint64_t *value) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int rc = -1;
    Elf64_Ehdr eh;
    Elf64_Phdr *ph = NULL;
    Elf64_Shdr *sh = NULL;
    Elf64_Sym *syms = NULL;
    char *str = NULL;
    if (pread_all(fd, &eh, sizeof eh, 0) || memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_phentsize != sizeof *ph ||
        eh.e_shentsize != sizeof *sh)
        goto out;
    ph = calloc(eh.e_phnum, sizeof *ph);
    sh = calloc(eh.e_shnum, sizeof *sh);
    if (!ph || !sh || pread_all(fd, ph, eh.e_phnum * sizeof *ph, (off_t)eh.e_phoff) ||
        pread_all(fd, sh, eh.e_shnum * sizeof *sh, (off_t)eh.e_shoff))
        goto out;
    int x = -1;
    for (int i = 0; i < eh.e_phnum && x < 0; i++)
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X)) x = i;
    int ds = -1;
    for (int i = 0; i < eh.e_shnum && ds < 0; i++)
        if (sh[i].sh_type == SHT_DYNSYM) ds = i;
    if (x < 0 || ds < 0 || sh[ds].sh_link >= eh.e_shnum || !sh[ds].sh_entsize) goto out;
    const Elf64_Shdr *ss = &sh[sh[ds].sh_link];
    syms = malloc(sh[ds].sh_size);
    str = malloc(ss->sh_size + 1);
    if (!syms || !str || pread_all(fd, syms, sh[ds].sh_size, (off_t)sh[ds].sh_offset) ||
        pread_all(fd, str, ss->sh_size, (off_t)ss->sh_offset))
        goto out;
    str[ss->sh_size] = 0;
    for (size_t i = 0; i < sh[ds].sh_size / sh[ds].sh_entsize; i++) {
        if (syms[i].st_shndx == SHN_UNDEF || !syms[i].st_value || syms[i].st_name >= ss->sh_size) continue;
        if (strcmp(str + syms[i].st_name, name)) continue;
        *seg_off = ph[x].p_offset;
        *seg_vaddr = ph[x].p_vaddr;
        *value = syms[i].st_value;
        rc = 0;
        break;
    }
out:
    free(str);
    free(syms);
    free(sh);
    free(ph);
    close(fd);
    return rc;
}

/* Where `name` of the module `path` is in `pid`: the load bias comes from the mapping of the
 * executable segment (matched on its file offset), the offset from the file. */
static int remote_sym(pid_t pid, const char *path, const char *name, uint64_t *addr) {
    uint64_t off, vaddr, value;
    if (elf_lookup(path, name, &off, &vaddr, &value) < 0) return -1;
    char p[64], line[512];
    snprintf(p, sizeof p, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(p, "re");
    if (!f) return -1;
    int rc = -1;
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        unsigned long o;
        char perms[8], file[300] = "";
        if (sscanf(line, "%llx-%llx %7s %lx %*s %*s %299s", &a, &b, perms, &o, file) < 4) continue;
        if (strcmp(file, path) || !strchr(perms, 'x') || o != off) continue;
        *addr = a - vaddr + value;
        rc = 0;
        break;
    }
    fclose(f);
    return rc;
}

/* ---- ptrace ---------------------------------------------------------------- */

/* Once cancelled, a wait ends `grace` ms later at the latest; grace < 0: the cleanup's waits,
 * which run to their (short) timeout whatever happens. */
static int wait_stop(pid_t tid, long timeout_ms, int *st, long grace) {
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        pid_t r = waitpid(tid, st, __WALL | WNOHANG);
        if (r == tid) return 0;
        if (r < 0 && errno != EINTR) return -1;
        long el = ms_since(&t0);
        if (grace >= 0 && cancelled() && el + grace < timeout_ms) timeout_ms = el + grace;
        if (el >= timeout_ms) {
            errno = grace >= 0 && cancelled() ? ECANCELED : ETIMEDOUT;
            return -1;
        }
        sleep_ms(1);
    }
}

static int get_regs(pid_t tid, struct regs *r) {
    struct iovec io = {r, sizeof *r};
    return ptrace(PTRACE_GETREGSET, tid, (void *)NT_PRSTATUS, &io) < 0 ? -1 : 0;
}

static int set_regs(pid_t tid, const struct regs *r) {
    struct iovec io = {(void *)r, sizeof *r};
    return ptrace(PTRACE_SETREGSET, tid, (void *)NT_PRSTATUS, &io) < 0 ? -1 : 0;
}

static int stop_all(pid_t pid, struct thread *th, int *n) {
    char dir[64];
    snprintf(dir, sizeof dir, "/proc/%d/task", (int)pid);
    DIR *d = opendir(dir);
    if (!d) {
        fail("%s: %s", dir, strerror(errno));
        return -1;
    }
    struct dirent *e;
    *n = 0;
    while ((e = readdir(d)) && *n < MAX_THREADS) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        pid_t tid = (pid_t)atoi(e->d_name);
        if (ptrace(PTRACE_SEIZE, tid, NULL, NULL) == 0) {
            th[*n].tid = tid;
            th[*n].stopped = 0;
            th[*n].have_saved = 0;
            (*n)++;
        } else if (errno != ESRCH) {             /* ESRCH: the thread just ended */
            fail("ptrace(SEIZE, %d): %s", (int)tid, strerror(errno));
            closedir(d);
            return -1;
        }
    }
    closedir(d);
    for (int i = 0; i < *n; i++) ptrace(PTRACE_INTERRUPT, th[i].tid, NULL, NULL);
    for (int i = 0; i < *n; i++) {
        int st;
        if (wait_stop(th[i].tid, STOP_MS, &st, 0) < 0) {
            if (errno == ECHILD) continue;          /* exited meanwhile */
            fail("thread %d did not stop: %s", (int)th[i].tid, strerror(errno));
            return -1;
        }
        if (!WIFSTOPPED(st) || get_regs(th[i].tid, &th[i].saved) < 0) {
            fail("thread %d: no registers", (int)th[i].tid);
            return -1;
        }
        th[i].stopped = th[i].have_saved = 1;
    }
    return 0;
}

/* Stop a thread we let run (a remote call that did not come back): 0 once it is stopped,
 * 1 if it is gone, -1 if it keeps running. */
static int restop(struct thread *t) {
    if (t->stopped) return 0;
    int st;
    ptrace(PTRACE_INTERRUPT, t->tid, NULL, NULL);
    if (wait_stop(t->tid, 200, &st, -1) < 0) return errno == ECHILD ? 1 : -1;
    if (!WIFSTOPPED(st)) return 1;
    t->stopped = 1;
    return 0;
}

static void resume_all(struct thread *th, int n) {
    for (int i = 0; i < n; i++) {
        /* DETACH needs a stopped tracee */
        int r = restop(&th[i]);
        if (th[i].have_saved && (r < 0 || (r == 0 && set_regs(th[i].tid, &th[i].saved) < 0))) g_unrestored = 1;
        ptrace(PTRACE_DETACH, th[i].tid, NULL, NULL);
        /* a thread that died while we traced it is ours to reap, or it stays a zombie */
        int st;
        while (waitpid(th[i].tid, &st, __WALL | WNOHANG) > 0) {}
    }
}

/* One call on thread t with the stack at sp; *ret = x0. */
static int call(struct thread *t, uint64_t sp, uint64_t fn, const uint64_t *args, int nargs, uint64_t *ret) {
    struct regs r = t->saved;
    r.pc = fn;
    r.sp = sp;
    r.x[30] = 0;
    for (int i = 0; i < 8; i++) r.x[i] = i < nargs ? args[i] : 0;
    int rc = -1, back;
    if (set_regs(t->tid, &r) < 0 || ptrace(PTRACE_CONT, t->tid, NULL, NULL) < 0) {
        fail("start of a remote call: %s", strerror(errno));
        goto out;
    }
    t->stopped = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long limit = CALL_MS;
    for (;;) {
        int st;
        if (cancelled() && limit == CALL_MS) limit = ms_since(&t0) + CANCEL_GRACE_MS;
        long left = (limit < CALL_MS ? limit : CALL_MS) - ms_since(&t0);
        if (left <= 0 || wait_stop(t->tid, left, &st, CANCEL_GRACE_MS) < 0) {
            fail(cancelled() ? "cancelled during a remote call" : "remote call did not return");
            goto out;
        }
        if (!WIFSTOPPED(st)) {
            fail("the target exited during a remote call");
            goto out;
        }
        t->stopped = 1;
        struct regs cur;
        if (get_regs(t->tid, &cur) < 0) goto out;
        if (cur.pc == 0) {
            *ret = cur.x[0];
            rc = 0;
            goto out;
        }
        int sig = WSTOPSIG(st);
        if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGABRT || sig == SIGTRAP) {
            fail("remote call faulted (signal %d at %#llx)", sig, (unsigned long long)cur.pc);
            goto out;
        }
        if (ptrace(PTRACE_CONT, t->tid, NULL, NULL) == 0) t->stopped = 0;   /* unrelated stop: swallow it */
    }
out:
    /* A call that timed out is abandoned where it is: the thread is stopped and gets its
     * registers back, or the failure says so. */
    back = restop(t);
    if (back < 0 || (back == 0 && set_regs(t->tid, &t->saved) < 0)) {
        g_unrestored = 1;
        return -1;
    }
    return back == 0 ? rc : -1;
}

/* Is `pc` inside the dynamic linker? A dlopen() from there re-enters a linker that is in the
 * middle of loading something and aborts the process ("Load CHECK 'did_read_' failed"). */
static int in_linker(pid_t pid, uint64_t pc) {
    char p[64], line[512];
    snprintf(p, sizeof p, "/proc/%d/maps", (int)pid);
    FILE *f = fopen(p, "re");
    if (!f) return 0;
    int hit = 0;
    while (!hit && fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        if (sscanf(line, "%llx-%llx", &a, &b) == 2 && pc >= a && pc < b) hit = strstr(line, "/linker64") != NULL;
    }
    fclose(f);
    return hit;
}

static int poke(int memfd, uint64_t addr, const char *s) {
    size_t n = strlen(s) + 1;
    return pwrite(memfd, s, n, (off_t)addr) == (ssize_t)n ? 0 : -1;
}

int inject_call(pid_t pid, const char *lib, const char *sym, const char *arg, int ready_ms, long *ret,
                char *err, size_t errlen) {
    g_err = err;
    g_errlen = errlen;
    g_unrestored = 0;
    if (err && errlen) err[0] = 0;
    if (strlen(lib) >= PAGE || strlen(sym) >= PAGE || (arg && strlen(arg) >= PAGE)) {
        fail("argument too long");
        return -1;
    }
    /* A process seized while its linker still maps segments cannot make progress:
     * wait until libc and libdl are there before stopping it. */
    uint64_t f_mmap = 0, f_munmap = 0, f_dlopen = 0, f_dlsym = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (remote_sym(pid, LIBC, "mmap", &f_mmap) < 0 || remote_sym(pid, LIBC, "munmap", &f_munmap) < 0 ||
           remote_sym(pid, LIBDL, "dlopen", &f_dlopen) < 0 || remote_sym(pid, LIBDL, "dlsym", &f_dlsym) < 0) {
        if (kill(pid, 0) < 0 && errno == ESRCH) {
            fail("process %d is gone", (int)pid);
            return -1;
        }
        if (cancelled()) {
            fail("cancelled");
            return -1;
        }
        if (ms_since(&t0) >= ready_ms) {
            fail("libc/libdl not mapped in %d", (int)pid);
            return -1;
        }
        sleep_ms(2);
    }

    static struct thread th[MAX_THREADS];
    int n = 0, rc = -1, memfd = -1;
    uint64_t page = 0, x;
    struct thread *t = NULL;
    for (int tries = 0;; tries++) {
        if (stop_all(pid, th, &n) < 0) goto out;
        t = NULL;
        for (int i = 0; i < n; i++)
            if (th[i].tid == pid && th[i].stopped) t = &th[i];   /* the main thread: its TLS is set up */
        if (!t) {
            fail("the main thread did not stop");
            goto out;
        }
        int busy = 0;                                   /* any thread: the linker's lock */
        for (int i = 0; i < n && !busy; i++) busy = th[i].stopped && in_linker(pid, th[i].saved.pc);
        if (!busy) break;
        resume_all(th, n);                              /* let it finish that load */
        n = 0;
        t = NULL;
        if (cancelled()) {
            fail("cancelled");
            goto out;
        }
        if (tries >= 100) {
            fail("the main thread stays in the linker");
            goto out;
        }
        sleep_ms(10);
    }
    /* below the interrupted sp, 16-aligned, clear of the red zone */
    uint64_t sp = (t->saved.sp - 0x800) & ~(uint64_t)0xf;
    char p[64];
    snprintf(p, sizeof p, "/proc/%d/mem", (int)pid);
    memfd = open(p, O_RDWR | O_CLOEXEC);
    if (memfd < 0) {
        fail("%s: %s", p, strerror(errno));
        goto out;
    }
    uint64_t a_mmap[6] = {0, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, (uint64_t)-1, 0};
    if (call(t, sp, f_mmap, a_mmap, 6, &page) < 0) goto out;
    if (!page || page == (uint64_t)-1) {
        page = 0;
        fail("remote mmap failed");
        goto out;
    }
    if (poke(memfd, page, lib) || poke(memfd, page + PAGE, sym) || (arg && poke(memfd, page + 2 * PAGE, arg))) {
        fail("write to %d: %s", (int)pid, strerror(errno));
        goto out;
    }
    uint64_t handle, fn;
    uint64_t a_open[2] = {page, RTLD_NOW};
    if (call(t, sp, f_dlopen, a_open, 2, &handle) < 0) goto out;
    if (!handle) {
        fail("dlopen(%s) failed in %d", lib, (int)pid);
        goto out;
    }
    uint64_t a_sym[2] = {handle, page + PAGE};
    if (call(t, sp, f_dlsym, a_sym, 2, &fn) < 0) goto out;
    if (!fn) {
        fail("%s not found in %s", sym, lib);
        goto out;
    }
    uint64_t a_fn[1] = {arg ? page + 2 * PAGE : 0};
    if (call(t, sp, fn, a_fn, 1, &x) < 0) goto out;
    *ret = (long)(int)x;                                /* the arm functions return int */
    rc = 0;
out:
    if (page && t && t->stopped && !cancelled()) {     /* cancelled: the 3 pages stay */
        uint64_t a_unmap[2] = {page, 3 * PAGE}, ignored;
        call(t, (t->saved.sp - 0x800) & ~(uint64_t)0xf, f_munmap, a_unmap, 2, &ignored);
    }
    if (memfd >= 0) close(memfd);
    resume_all(th, n);
    return g_unrestored ? -2 : rc;
}
