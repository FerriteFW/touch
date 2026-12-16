#!/usr/bin/env python3
"""Package a release after ./head release VERSION built build-release/ and setup/build-release/.

dist/VERSION/
  ferrite-touch-VERSION-install.bin   for the web loader, from 0x2000: bootloader, partition table, a blank otadata
                                      (so the setup image starts first), setup in ota_0, Ferrite Touch in ota_1
  ferrite-touch-VERSION-update.bin    Ferrite Touch alone, for updates over Wi-Fi (tools/head.py ota, the web page)
  ferrite-touch-VERSION.elf           for decoding core dumps
  manifest.json                       ESP Web Tools: ESP32-P4 before v3 silicon only (Guition JC1060P470 V2)
  SHA256SUMS

Refuses if anything from secrets/ reached the build.
"""
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAIN = ROOT / "build-release"
SETUP = ROOT / "setup" / "build-release"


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


def main():
    if len(sys.argv) != 2:
        die("usage: tools/release.py VERSION")
    v = sys.argv[1]
    for d, want in ((MAIN, "rm08head"), (SETUP, "rm08head-setup")):
        name, version = app_desc(d / f"{want}.bin")
        if (name, version) != (want, v):
            die(f"{d}: {name} {version}, wanted {want} {v}")

    # nothing private in the image: no built-in Wi-Fi or token, and none of secrets/'s values anywhere in it
    cfg = sdk(MAIN / "sdkconfig")
    for k in ("CONFIG_RM08HEAD_WIFI_SSID", "CONFIG_RM08HEAD_WIFI_PASS", "CONFIG_RM08HEAD_OTA_TOKEN"):
        if cfg.get(k) != '""':
            die(f"{k} is set in the release build")
    secrets = ROOT / "secrets" / "sdkconfig.secrets"
    if secrets.exists():
        vals = [x.strip('"') for x in sdk(secrets).values() if len(x.strip('"')) >= 4]
        tok = ROOT / "secrets" / "token"
        if tok.exists() and len(tok.read_text().strip()) >= 4:
            vals.append(tok.read_text().strip())
        for f in (MAIN / "rm08head.bin", SETUP / "rm08head-setup.bin"):
            blob = f.read_bytes()
            for s in vals:
                if s.encode() in blob:
                    die(f"{f.name} contains a value from secrets/: not released")

    out = ROOT / "dist" / v
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    blank = out / "otadata-blank.bin"
    blank.write_bytes(b"\xff" * 0x2000)
    install = out / f"ferrite-touch-{v}-install.bin"
    subprocess.run(["uvx", "esptool", "--chip", "esp32p4", "merge-bin", "-o", str(install),
                    "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB",
                    "0x2000", str(MAIN / "bootloader" / "bootloader.bin"),
                    "0x8000", str(MAIN / "partition_table" / "partition-table.bin"),
                    "0xf000", str(blank),
                    "0x20000", str(SETUP / "rm08head-setup.bin"),
                    "0x420000", str(MAIN / "rm08head.bin")], check=True)
    blank.unlink()
    shutil.copy(MAIN / "rm08head.bin", out / f"ferrite-touch-{v}-update.bin")
    shutil.copy(MAIN / "rm08head.elf", out / f"ferrite-touch-{v}.elf")

    manifest = {
        "name": "Ferrite Touch",
        "version": v,
        "home_assistant_domain": None,
        "new_install_prompt_erase": True,
        "builds": [{
            "chipFamily": "ESP32-P4",
            "chipVariant": "rev0",  # the pre-v3 silicon these panels carry; the image is built for it
            "parts": [{"path": install.name, "offset": 0x2000}],
        }],
    }
    del manifest["home_assistant_domain"]
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")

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
