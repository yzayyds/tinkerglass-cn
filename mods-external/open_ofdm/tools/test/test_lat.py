# SPDX-License-Identifier: AGPL-3.0-or-later
"""Synthetic test of latency.py. Usage: test_lat.py WORKDIR [name ...]"""
import json
import os
import sys

import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import latency
import make_lat
from dvrlib import ToolError

CASES = {
    'clean22': dict(lat_ms=22, seed=1, flicker=0, ae=False, shake=0, direct=0, noise=1.5, readout=0, quad_ae=False),
    'real22': dict(lat_ms=22, seed=2),
    'real41': dict(lat_ms=41, seed=3),
    'locked22': dict(lat_ms=22, seed=12, ae=False),
    'locked41': dict(lat_ms=41, seed=13, ae=False),
    'direct': dict(lat_ms=41, seed=4, direct=1.2),
    'fade': dict(lat_ms=30, seed=5, rise=0.040),
    'shaky': dict(lat_ms=33, seed=6, shake=10, noise=5),
    'roll': dict(lat_ms=28, seed=7, readout=4.0, lens_at=(0.6, 0.68), lens_r=0.22),
    'low': dict(lat_ms=12, seed=8, direct=0.5),
    'drops': dict(lat_ms=25, seed=9, drop=0.03, tb=2400, flicker=0.6),
}

if __name__ == '__main__':
    work = sys.argv[1]
    for name in sys.argv[2:] or CASES:
        p = os.path.join(work, 'lat_%s.mov' % name)
        if not os.path.exists(p + '.json'):
            make_lat.make(p, **CASES[name])
        tr = json.load(open(p + '.json'))
        try:
            c = latency.measure(p, None, None, None, lambda s: None)
        except ToolError as e:
            print('%-8s true %.1f  FAILED: %s' % (name, tr['median'], e))
            continue
        o, sw, tv = c.out, np.array(tr['switch']), np.array(tr['truth'])
        e, t0e = [], []
        for r in o['rows']:
            if r['ok']:
                k = int(np.argmin(abs(sw - r['t0'])))
                e.append(r['ms'] - tv[k])
        gh, gw = c.lens.shape
        s = c.scale * latency.CELL
        x, y, w, h = tr['lens']
        yy, xx = np.mgrid[0:gh, 0:gw]
        inside = np.hypot((xx + .5) * s - x - w / 2, (yy + .5) * s - y - h / 2) < w / 2
        print('%-8s true %.1f found %.1f +-%.1f (on %.1f off %.1f) | per flash error mean %+.2f sd %.2f worst %.1f | used %d of %d | '
              'readout true %.1f found %.1f (%s) corr %+.1f | flicker %s rise %.1f | lens cells %d, outside %d, room cells in lens %d' % (
                  name, np.median(tv), o['all']['median'], o['all']['err'], o.get('on', {}).get('median', np.nan), o.get('off', {}).get('median', np.nan),
                  np.mean(e), np.std(e), np.max(np.abs(e)), len(e), len(tv), tr['readout'], -o['roll'], o['roll_measured'], o['roll_corr'],
                  o['flicker'], o['rise'], c.lens.sum(), (c.lens & ~inside).sum(), (c.room & inside).sum()))
        for m in o['warnings']:
            print('           ! ' + m)
