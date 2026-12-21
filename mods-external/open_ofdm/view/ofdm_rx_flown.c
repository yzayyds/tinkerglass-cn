/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The receiver as flown on 2026-12-19 (ofdm_rx.h), under names of its own. Its file is that one, but for softening. */
#define RX_NAME(x) ofdm_flown_##x
#include "ofdm_rx_names.h"
#include "ofdm_channel_v3.h"        /* in place of ofdm_channel.h: the same include guard */
#include "ofdm_frontend_flown.inc"
