/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>

long wl_codec_vdec_recv_dump(void *obj, const void *data, unsigned len) {
    if (errno != EPERM || !obj || !data) return -100;
    errno = ENOSPC;
    return 77 + len;
}
