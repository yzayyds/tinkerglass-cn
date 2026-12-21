# SPDX-License-Identifier: AGPL-3.0-or-later
"""Synthetic test of sidebyside.py. Usage: test_ab.py SOURCE WORKDIR [name ...]"""
import json
import os
import sys
import time

import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import make_ab
import sidebyside as sb
from dvrlib import ToolError

CASES = {
    # A starts 317 frames earlier than B, B with real timestamps
    'base': dict(a=(0, 2400), b=(317, 2700), n=2700, seed=1),
    # B starts earlier, 4:3 with bars against stretched 16:9, more damage and losses on B
    'bars': dict(a=(700, 2600), b=(0, 2300), n=2700, seed=2, b_shape='4:3', b_drop=0.03, brk=(0.03, 0.15)),
    # B's recorder hides its lost frames (constant timestamps)
    'hidden': dict(a=(100, 2500), b=(400, 2700), n=2700, seed=3, b_cfr=True, b_drop=0.02),
    # short overlap of 8 s
    'short': dict(a=(0, 1200), b=(720, 2700), n=2700, seed=4),
    # both 60 fps recorders, B heavy damage
    'sixty': dict(a=(0, 2000), b=(50, 2300), n=2700, seed=5, a_kind='60', brk=(0.0, 0.5)),
    # must be refused: two parts of the same flight in the same place, no common time
    'other': dict(a=(0, 1500), b=(0, 1500), n=1500, seed=6, start_b=66),
    'other2': dict(a=(0, 1500), b=(1500, 2700), n=2700, seed=7),
}


def check(name, pa, pb, truth):
    t0 = time.time()
    lines = []
    try:
        m = sb.analyse(pa, pb, log=lines.append)
    except ToolError as e:
        print('%-7s REFUSED (%.0f s): %s' % (name, time.time() - t0, e))
        print('   ' + '\n   '.join(lines[-5:]))
        return
    q = sb.measure(m, lines.append)
    print('   ' + '\n   '.join(lines))
    ia, ib = np.array(truth['ia']), np.array(truth['ib'])
    both = (m['fa'] >= 0) & (m['fb'] >= 0)
    e = ia[m['fa'][both]] - ib[m['fb'][both]]
    lo, hi = max(ia[0], ib[0]), min(ia[-1], ib[-1])
    n = hi - lo + 1
    la = n - ((ia >= lo) & (ia <= hi)).sum()
    lb = n - ((ib >= lo) & (ib <= hi)).sum()
    print('%-7s pairs %d: exact %.2f%%, off by one %.2f%%, worse %.2f%% | level %s | %.0f s' % (
        name, both.sum(), 100 * (e == 0).mean(), 100 * (abs(e) == 1).mean(), 100 * (abs(e) > 1).mean(), m['level'], time.time() - t0))
    print('        source frames true %d found %d | lost A true %d found %d | lost B true %d found %d (silent %d)' % (
        n, m['n'], la, q['a']['lost'], lb, q['b']['lost'], m['silent']))
    sa = dict(zip(ia, truth['share_a']))
    sbb = dict(zip(ib, truth['share_b']))
    ta = [sa[ia[i]] for i in m['fa'][both]]
    tb = [sbb[ib[i]] for i in m['fb'][both]]
    for s, t, f in (('A', ta, q['a']['share'][both]), ('B', tb, q['b']['share'][both])):
        t = np.array(t)
        print('        broken %s: true %.2f%% found %.2f%% | damaged frames %d, noticed %d, false alarms (>2%%) %d' % (
            s, 100 * t.mean(), 100 * f.mean(), (t > 0.01).sum(), ((t > 0.01) & (f > 0.005)).sum(), ((t == 0) & (f > 0.02)).sum()))
    for s in sb.summary(m, q, 'A', 'B'):
        print('      > ' + s)


if __name__ == '__main__':
    src, work = sys.argv[1:3]
    for name in sys.argv[3:] or CASES:
        c = dict(CASES[name])
        c.setdefault('start', float(os.environ.get('SRC_START', 0)))
        j = os.path.join(work, name + '.json')
        if not os.path.exists(j):
            make_ab.make(src, work, name, **c)
        check(name, os.path.join(work, name + '_A.mov'), os.path.join(work, name + '_B.ts'), json.load(open(j)))
