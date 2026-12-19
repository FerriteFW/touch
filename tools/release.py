#!/usr/bin/env python3
"""Package a release after ./head release VERSION built every board's main and setup images.

dist/VERSION/, for each board (BOARDS below):
  (BOARD: a board's key, or for one with a build per chip, each build's own name: crowpanel-10, crowpanel-10-v2)
  ferrite-touch-VERSION-BOARD-install.bin   for the web loader, from 0x2000: bootloader, partition table, a blank
                                            otadata (so the setup image starts first), setup in ota_0, Ferrite Touch
                                            in ota_1
  ferrite-touch-VERSION-BOARD-update.bin    Ferrite Touch alone, for updates over Wi-Fi (tools/head.py ota, the web page)
  ferrite-touch-VERSION-BOARD.elf           for decoding core dumps
  manifest-KEY.json                         ESP Web Tools: each of the board's builds for its silicon only
SHA256SUMS

Refuses if anything from secrets/ reached a build.
"""
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# key (the site's picker, manifest-KEY.json), the name testers see, then its builds: the build folders' suffix
# (./head release) and ESP Web Tools' chip variant. A board made with either silicon has a build for each, and the
# loader writes the one for the chip it finds.
BOARDS = [
    ("jc1060p470", "Guition JC1060P470 V2", [("", "rev0")]),                      # pre-v3 ESP32-P4
    ("waveshare-7b", "Waveshare ESP32-P4-WIFI6-Touch-LCD-7B",
     [("-waveshare-7b-v1", "rev0"),       # pre-v3 silicon, as some Rev1.1 boards carry
      ("-waveshare-7b", "rev300")]),      # v3 silicon
    ("crowpanel-10", "Elecrow CrowPanel Advanced 10.1in ESP32-P4",
     [("-crowpanel-10", "rev0"),          # hardware V1.x: pre-v3
      ("-crowpanel-10-v2", "rev300")]),   # hardware V2.0: ESP32-P4 v3.2
]


def die(m):
    sys.exit(f"release: {m}")


def sdk(path):
    out = {}
    for line in path.read_text().splitlines():
        m = re.match(r"(CONFIG_\w+)=(.*)", line)
        if m:
            out[m.group(1)] = m.group(2)
    return out


def app_desc(binary):
    """project_name and version from an app image's esp_app_desc_t (after the 24-byte image and 8-byte segment
    headers)."""
    b = binary.read_bytes()[32:32 + 256]
    if int.from_bytes(b[0:4], "little") != 0xABCD5432:
        die(f"{binary.name}: no app description")
    version = b[16:48].split(b"\0")[0].decode()
    name = b[48:80].split(b"\0")[0].decode()
    return name, version


def secret_values():
    secrets = ROOT / "secrets" / "sdkconfig.secrets"
    vals = []
    if secrets.exists():
        vals = [x.strip('"') for x in sdk(secrets).values() if len(x.strip('"')) >= 4]
    tok = ROOT / "secrets" / "token"
    if tok.exists() and len(tok.read_text().strip()) >= 4:
        vals.append(tok.read_text().strip())
    return vals


def check(main, setup, v, vals):
    for d, want in ((main, "rm08head"), (setup, "rm08head-setup")):
        name, version = app_desc(d / f"{want}.bin")
        if (name, version) != (want, v):
            die(f"{d}: {name} {version}, wanted {want} {v}")
    # nothing private in the image: no built-in Wi-Fi or token, and none of secrets/'s values anywhere in it
    cfg = sdk(main / "sdkconfig")
    for k in ("CONFIG_RM08HEAD_WIFI_SSID", "CONFIG_RM08HEAD_WIFI_PASS", "CONFIG_RM08HEAD_OTA_TOKEN"):
        if cfg.get(k) != '""':
            die(f"{k} is set in the release build")
    for f in (main / "rm08head.bin", setup / "rm08head-setup.bin"):
        blob = f.read_bytes()
        for s in vals:
            if s.encode() in blob:
                die(f"{f.name} contains a value from secrets/: not released")


def main():
    if len(sys.argv) != 2:
        die("usage: tools/release.py VERSION")
    v = sys.argv[1]
    vals = secret_values()
    for _, _, bl in BOARDS:
        for x, _ in bl:
            check(ROOT / f"build-release{x}", ROOT / "setup" / f"build-release{x}", v, vals)

    out = ROOT / "dist" / v
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    blank = out / "otadata-blank.bin"
    blank.write_bytes(b"\xff" * 0x2000)
    for key, name, bl in BOARDS:
        parts = []
        for x, variant in bl:
            main_dir, setup_dir = ROOT / f"build-release{x}", ROOT / "setup" / f"build-release{x}"
            bkey = x[1:] if x else key  # the build's own name in its files
            install = out / f"ferrite-touch-{v}-{bkey}-install.bin"
            subprocess.run(["uvx", "esptool", "--chip", "esp32p4", "merge-bin", "-o", str(install),
                            "--target-offset", "0x2000",  # the file starts at 0x2000, where the manifest writes it
                            "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB",
                            "0x2000", str(main_dir / "bootloader" / "bootloader.bin"),
                            "0x8000", str(main_dir / "partition_table" / "partition-table.bin"),
                            "0xf000", str(blank),
                            "0x20000", str(setup_dir / "rm08head-setup.bin"),
                            "0x420000", str(main_dir / "rm08head.bin")], check=True)
            shutil.copy(main_dir / "rm08head.bin", out / f"ferrite-touch-{v}-{bkey}-update.bin")
            shutil.copy(main_dir / "rm08head.elf", out / f"ferrite-touch-{v}-{bkey}.elf")
            # the silicon this build is for: the loader picks the build for the chip it finds, refuses any other
            parts.append({"chipFamily": "ESP32-P4", "chipVariant": variant,
                          "parts": [{"path": install.name, "offset": 0x2000}]})
        manifest = {"name": f"Ferrite Touch for the {name}", "version": v, "new_install_prompt_erase": True,
                    "builds": parts}
        (out / f"manifest-{key}.json").write_text(json.dumps(manifest, indent=2) + "\n")
    blank.unlink()

    sums = []
    for f in sorted(out.iterdir()):
        if f.name != "SHA256SUMS":
            sums.append(f"{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.name}")
    (out / "SHA256SUMS").write_text("\n".join(sums) + "\n")
    print(f"release {v}: {out}")
    for f in sorted(out.iterdir()):
        print(f"  {f.stat().st_size:>9}  {f.name}")


if __name__ == "__main__":
    main()
