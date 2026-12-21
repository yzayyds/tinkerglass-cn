#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""make_osd_font.py default.mcm > view/osd_font_bf.h

Betaflight's OSD font (betaflight-configurator, resources/osd/2/default.mcm, GPL-3.0) as a C table: 256 characters of
12 x 18 dots, 2 bits a dot, as the MAX7456 has them (00 black, 10 white, else clear), 54 bytes a character."""
import sys

rows = open(sys.argv[1]).read().split()
if rows[0] != "MAX7456" or len(rows) != 1 + 256 * 64:
    sys.exit("not a MAX7456 font of 256 characters")
data = [int(v, 2) for v in rows[1:]]
print("/* SPDX-License-Identifier: GPL-3.0-only */")
print("/* Made by tools/make_osd_font.py from betaflight-configurator, resources/osd/2/default.mcm")
print(" * (https://github.com/betaflight/betaflight-configurator, GNU General Public License v3.0). Do not edit. */")
print("#ifndef OFDM_OSD_FONT_BF_H\n#define OFDM_OSD_FONT_BF_H\n#include <stdint.h>")
print("static const uint8_t OSD_FONT_BF[256][54] = {")
for c in range(256):
    print("{" + ",".join(str(b) for b in data[c * 64:c * 64 + 54]) + "},")
print("};\n#endif")
