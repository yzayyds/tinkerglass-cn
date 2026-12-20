/*
 * snow_ctl_proto.h — RAM-only abstract-namespace AF_UNIX control packet shared
 * between snow.so (preload inside dji_glasses) and snow_ctl (action binary).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_CTL_PROTO_H
#define SNOW_CTL_PROTO_H

#include <stdint.h>

#ifdef SNOW_HAS_CONTRACT
#include "tg_snow_contract.h"
#endif

#ifndef TG_SNOW_CTL_SOCKET
#define TG_SNOW_CTL_SOCKET "tg.snow.ctl"
#endif

#ifndef TG_SNOW_CTL_MAGIC
#define TG_SNOW_CTL_MAGIC 0x534E4F57u /* "SNOW" = 1397641047 */
#endif

enum snow_ctl_cmd {
    SNOW_CMD_SHAKE = 1,
};

typedef struct snow_ctl_pkt {
    uint32_t magic;
    uint32_t req_id; /* non-zero monotonic/unique request token */
    uint32_t cmd;    /* enum snow_ctl_cmd */
    uint32_t reserved;
} snow_ctl_pkt;

#endif /* SNOW_CTL_PROTO_H */
