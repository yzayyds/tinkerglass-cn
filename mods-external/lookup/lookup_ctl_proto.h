/*
 * lookup_ctl_proto.h — RAM-only abstract-namespace AF_UNIX control packet shared
 * between lookup.so (preload inside dji_glasses) and lookup_ctl (action binary).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LOOKUP_CTL_PROTO_H
#define LOOKUP_CTL_PROTO_H

#include <stdint.h>

#include "lookup_contract.h"

enum lookup_ctl_cmd {
    LOOKUP_CMD_SET_NEUTRAL = 1,
    LOOKUP_CMD_RESET_NEUTRAL = 2,
    LOOKUP_CMD_SET_NEUTRAL_DEG = 3,
};

typedef struct lookup_ctl_pkt {
    uint32_t magic;
    uint32_t req_id;    /* non-zero monotonic/unique request token */
    uint32_t cmd;       /* enum lookup_ctl_cmd */
    uint32_t reserved;
    int32_t pitch_d10;  /* tenths of deg for LOOKUP_CMD_SET_NEUTRAL_DEG */
    int32_t roll_d10;   /* tenths of deg for LOOKUP_CMD_SET_NEUTRAL_DEG */
} lookup_ctl_pkt;

_Static_assert(sizeof(lookup_ctl_pkt) == 24, "lookup_ctl_pkt layout");

#endif /* LOOKUP_CTL_PROTO_H */
