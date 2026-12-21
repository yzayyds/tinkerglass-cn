#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The DSP commands that "Correct after combining" adds (ant4/hook/ap_ofdm.c, S2_AP_REFINE), run in the CEVA simulator with
strict timing on the unchanged DSP image: spread 60 factors over 1024 bins, put them on a symbol, gather scattered pilots.
python3 test/refine_dsp_test.py"""
import random, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "ant4" / "dsp"))
import build_dsp as bd
import ceva_sim

got = {}
bd.verify_dsp_rpc = lambda words, **kw: got.update(words=words, **kw)      # wants the place where the DSP waits
bd.build_dsp_rpc_container(verify=True)
BATCH, FIX, IDX, RAMP, FAST = 0x2A800, 0x2AF00, 0x2B000, 0x26000, 0x2A280   # as in ap_ofdm.c
Z, GPST = 0x4C000, 0x52800

def step(b):
    return 30 + (b >> 4) if b < 480 else (b - 544) >> 4 if b >= 544 else 59 if b < 512 else 0

def run(cmds, mem):
    """OP_EXEC_BATCH as the AP starts it; returns the simulator and the packets it took"""
    for i, c in enumerate(cmds):
        for j, v in enumerate(c):
            mem[BATCH + 20 * i + 4 * j] = v
    pc = got["poll_pc"]
    s = ceva_sim.CevaSim(got["words"], base_addr=0x2C0, dmem=mem, strict_timing=True, cpm_regs={0x24: 0})
    s.run(start_addr=0x2D0, stop_at={pc}, max_packets=500)
    for a, v in ((bd.RPC_MBOX_A0_ADDR, BATCH), (bd.RPC_MBOX_A1_ADDR, len(cmds)), (bd.RPC_MBOX_A2_ADDR, 0),
                 (bd.RPC_MBOX_A3_ADDR, 0), (bd.RPC_MBOX_STAT_ADDR, 0), (bd.RPC_MBOX_CMD_ADDR, bd.OP_EXEC_BATCH)):
        s.write_u32(a, v)
    p0 = s.pkt
    nxt = s._exec_one((pc - 0x2C0) // 2, pc)
    s.pkt += 1
    s.run(start_addr=0x2C0 + nxt * 2, stop_at={pc}, max_packets=100000)
    assert s.read_u32(bd.RPC_MBOX_STAT_ADDR) == bd.RPC_STATUS_OK
    return s, s.pkt - p0

def wrap(v):
    return ((v & 0xFFFF) ^ 0x8000) - 0x8000

def conj_mul(z, w):                                     # z * conj(w) >> 15
    zr, zi, wr, wi = wrap(z), wrap(z >> 16), wrap(w), wrap(w >> 16)
    return (((zr * wr + zi * wi) >> 15) & 0xFFFF) | ((((zi * wr - zr * wi) >> 15) & 0xFFFF) << 16)

rng = random.Random(5)
def iq(lim):
    return (rng.randint(-lim, lim) & 0xFFFF) | ((rng.randint(-lim, lim) & 0xFFFF) << 16)

fix = [iq(22000) for _ in range(60)]
z = [[iq(20000) for _ in range(1024)] for _ in range(4)]
fast = [[rng.randrange(1024) * 4 for _ in range(64)] for _ in range(4)]
mem = {FIX + 4 * i: w for i, w in enumerate(fix)}
mem.update({IDX + 4 * k: 4 * step(k) for k in range(1024)})
for f in range(4):
    mem.update({Z + 0x1000 * f + 4 * k: w for k, w in enumerate(z[f])})
    mem.update({FAST + 0x100 * f + 4 * i: w for i, w in enumerate(fast[f])})

base, n0 = run([(bd.OP_NOOP, 0, 0, 0, 0)], dict(mem))
s, n = run([(bd.OP_OFDM_GATHER, FIX, RAMP, 1024, IDX)] +
           [(bd.OP_CMUL_CONJ, RAMP, Z + 0x1000 * f, 1024, 0) for f in range(4)], dict(mem))
for k in range(1024):
    assert s.read_u32(RAMP + 4 * k) == fix[step(k)]
    for f in range(4):
        assert s.read_u32(Z + 0x1000 * f + 4 * k) == conj_mul(z[f][k], fix[step(k)]), (f, k)
c, m = run([(bd.OP_OFDM_GATHER, Z + 0x1000 * f, GPST + 0x180 * f + 68 * 4, 28, FAST + 0x100 * f + 36 * 4) for f in range(4)], dict(mem))
for f in range(4):
    for i in range(28):
        assert c.read_u32(GPST + 0x180 * f + 272 + 4 * i) == z[f][fast[f][36 + i] >> 2]
us = (n + m - 2 * n0) / 780.0
print(f"refine_dsp_test: ok, {n - n0} + {m - n0} packets a bank, {us:.1f} us at 780 MHz, {8 * us:.0f} us a chunk of 32 symbols")
