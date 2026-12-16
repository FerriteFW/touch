#!/usr/bin/env python3
"""Talk to rm08head over Wi-Fi.

  head.py info                 status JSON
  head.py log [--prev]         this boot's log, or the boot before (kept through a crash/reset)
  head.py tail                 live log (TCP 2323), Ctrl-C to stop
  head.py ota [FILE]           upload build/rm08head.bin (default); the head reboots into it and rolls back
                               by itself if the new image doesn't reach the network within 90 s
  head.py reboot
  head.py wifi SSID PASS       save new Wi-Fi credentials
  head.py coredump             fetch the core dump and decode it against build/rm08head.elf

Host: $RM08HEAD (default rm08head.local). Token: $RM08HEAD_TOKEN or secrets/token.
"""
import json
import os
import socket
import subprocess
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST = os.environ.get("RM08HEAD", "rm08head.local")


def token():
    t = os.environ.get("RM08HEAD_TOKEN")
    f = ROOT / "secrets" / "token"
    if not t and f.exists():
        t = f.read_text().strip()
    return t or ""


def req(path, data=None, method=None, timeout=10):
    r = urllib.request.Request(f"http://{HOST}{path}", data=data, method=method)
    if token():
        r.add_header("X-Token", token())
    if data is not None:
        r.add_header("Content-Type", "application/octet-stream")
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            return resp.read()
    except urllib.error.HTTPError as e:
        sys.exit(f"{path}: HTTP {e.code}: {e.read().decode(errors='replace').strip()}")


def info():
    return json.loads(req("/info"))


def main(argv):
    if not argv or argv[0] in ("-h", "--help", "help"):
        print(__doc__)
        return
    cmd, args = argv[0], argv[1:]
    if cmd == "info":
        print(json.dumps(info(), indent=1))
    elif cmd == "log":
        sys.stdout.write(req("/log/prev" if "--prev" in args else "/log").decode(errors="replace"))
    elif cmd == "tail":
        s = socket.create_connection((HOST, 2323), timeout=10)
        s.settimeout(None)
        try:
            while d := s.recv(4096):
                sys.stdout.write(d.decode(errors="replace"))
                sys.stdout.flush()
        except KeyboardInterrupt:
            pass
    elif cmd == "ota":
        files = [a for a in args if not a.startswith("--")]
        f = Path(files[0]) if files else ROOT / "build" / "rm08head.bin"
        data = f.read_bytes()
        before = info()
        st = json.loads(req("/status"))
        u = st.get("update") or {}
        if (st.get("relay") or u.get("phase") in (1, 2, 3)) and "--force" not in args:
            sys.exit(f"{HOST}: not sending: Ferrite Console has the radio (relay {st.get('relay')}, update phase "
                     f"{u.get('phase')}, {u.get('done')}/{u.get('total')}). Try again when it's done.")
        print(f"{HOST}: running {before['version']} from {before['partition']}; sending {f} ({len(data)} bytes)")
        t = time.time()
        print(req("/ota", data=data, timeout=180).decode().strip(), f"({time.time() - t:.1f} s)")
        print("waiting for it to come back", end="", flush=True)
        time.sleep(4)
        for _ in range(60):
            try:
                after = info()
                break
            except Exception:
                print(".", end="", flush=True)
                time.sleep(2)
        else:
            sys.exit("\nno answer after 2 minutes; if the new image is broken it rolls back within 90 s of boot")
        print(f"\nnow {after['version']} from {after['partition']} (ota_state {after['ota_state']}, "
              f"reset {after['reset']})")
        if after["partition"] == before["partition"]:
            sys.exit("still on the old partition: the update was rolled back. `head.py log --prev` shows why.")
    elif cmd == "reboot":
        print(req("/reboot", data=b"").decode().strip())
    elif cmd == "wifi":
        if len(args) != 2:
            sys.exit("usage: head.py wifi SSID PASS")
        q = urllib.parse.urlencode({"ssid": args[0], "pass": args[1]})
        print(req(f"/wifi?{q}", data=b"").decode().strip())
    elif cmd == "coredump":
        raw = req("/coredump", timeout=60)
        out = ROOT / "build" / "coredump.bin"
        out.write_bytes(raw)
        print(f"saved {out} ({len(raw)} bytes); decoding")
        subprocess.run([str(ROOT / "head"), "idf", "coredump-info", "--core", "build/coredump.bin"], check=False)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
