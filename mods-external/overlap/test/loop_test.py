#!/usr/bin/env python3
"""Drives the host build of the daemon over UDP like the phone does: hello, states, an old seq, bye.
On the PC there is no GFX1, so every ack says shown=0 and the status says "No pane". Run by test/run.sh."""
import os
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = 47810


def ask(sock, text):
    sock.sendto(text.encode(), ("127.0.0.1", PORT))
    try:
        data, _ = sock.recvfrom(600)
        return data.decode()
    except socket.timeout:
        return None


def main() -> int:
    run, data = tempfile.mkdtemp(), tempfile.mkdtemp()
    env = dict(os.environ, TG_RUN_DIR=run, TG_DATA_DIR=data, OVERLAP_ASSETS=os.path.join(ROOT, "assets"))
    proc = subprocess.Popen([os.path.join(ROOT, "build", "overlap_host"), "run"], env=env)
    failures = []

    def check(cond, what):
        if not cond:
            failures.append(what)
            print("FAIL:", what, file=sys.stderr)

    try:
        time.sleep(0.4)
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(1.0)
        here = ask(s, "OLP1 hello\napp=overlap\nversion=test\n")
        check(here is not None and here.startswith("OLP1 here\nmod=overlap\n") and "proto=1" in here, f"here: {here!r}")
        ack = ask(s, "OLP1 state\nsid=9\nseq=5\nphase=racing\nlaps=1\nlap_ms=1000\n")
        check(ack == "OLP1 ack\nseq=5\nshown=0\nlook=0\n", f"ack: {ack!r}")
        ack = ask(s, "OLP1 state\nsid=9\nseq=4\nphase=racing\n")          # older: still acked, not applied
        check(ack == "OLP1 ack\nseq=4\nshown=0\nlook=0\n", f"old ack: {ack!r}")
        look = "OLP1 look\nver=5\nanchor=bottom_right\nsize=compact\nshow=last,delta,land\nopacity=70\n"
        ack = ask(s, look)
        check(ack == "OLP1 ack\nseq=0\nshown=0\nlook=5\n", f"look ack: {ack!r}")
        saved = os.path.join(data, "layout.olp")
        check(os.path.exists(saved) and open(saved).read() == look, "layout not saved")
        ack = ask(s, "OLP1 state\nsid=9\nseq=6\nphase=racing\n")
        check(ack == "OLP1 ack\nseq=6\nshown=0\nlook=5\n", f"ack after look: {ack!r}")
        check(ask(s, "garbage") is None, "garbage answered")
        time.sleep(0.2)
        status = open(os.path.join(run, "status")).read()
        check("value=No pane" in status, f"status: {status!r}")
        s.sendto(b"OLP1 bye\n", ("127.0.0.1", PORT))
        time.sleep(0.2)
        status = open(os.path.join(run, "status")).read()
        check("value=Waiting" in status, f"status after bye: {status!r}")
    finally:
        proc.terminate()
        proc.wait(timeout=3)
    check(not os.path.exists(os.path.join(run, "status")), "status left after stop")
    log = open(os.path.join(run, "overlap.log")).read()
    check("layout 5: bottom_right compact, opacity 70" in log and "listening on UDP 47810" in log and "phone 127.0.0.1, session 9" in log and "stopped" in log, f"log: {log!r}")
    print("loop ok" if not failures else f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
