/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Somebody looking at the viewer's lock does not keep a viewer from starting, another viewer does:
 *   cc -Iview test/one_view_test.c -lpthread && ./a.out */
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "../view/one_view.h"

static char path[] = "/tmp/one_view_XXXXXX";
static volatile int quit, held;
static void *looks(void *a) {                               /* entry.c's view_running(), as if it were slow each time */
    (void)a;
    while (!quit) {
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (flock(fd, LOCK_SH | LOCK_NB) == 0) { held = 1; usleep(5000); held = 0; }
        close(fd);
        usleep(20000);
    }
    return NULL;
}

int main(void) {
    close(mkstemp(path));
    pthread_t t;
    pthread_create(&t, NULL, looks, NULL);
    int naive = 0;
    for (int i = 0; i < 40; i++) {
        while (!held) usleep(100);
        const int fd = open(path, O_RDWR | O_CLOEXEC);
        naive += flock(fd, LOCK_EX | LOCK_NB) != 0;         /* as it was */
        assert(one_view(fd) == 0);
        close(fd);
    }
    quit = 1; pthread_join(t, NULL);
    const int a = open(path, O_RDWR | O_CLOEXEC), b = open(path, O_RDWR | O_CLOEXEC);
    assert(one_view(a) == 0 && one_view(b) == -1);
    close(a);
    assert(one_view(b) == 0);
    unlink(path);
    printf("one view ok (a single try failed %d of 40 times)\n", naive);
    return 0;
}
