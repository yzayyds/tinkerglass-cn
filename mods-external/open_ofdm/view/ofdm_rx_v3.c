/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Receiver v3 (ofdm_rx.h), under names of its own. Its file is v3's, but for softening. */
#define RX_NAME(x) ofdm_v3_##x
#include "ofdm_rx_names.h"
#include "ofdm_channel_v3.h"        /* in place of ofdm_channel.h: the same include guard */
#include "ofdm_frontend_v3.inc"
