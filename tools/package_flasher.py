#!/usr/bin/env python3
"""Build the Wakey flasher packages (used by CI).

  python3 tools/package_flasher.py --images DIR --esptool DIR --out dist [--version 0.1.0]

--images   folder with wakey-factory.bin, wakey-bootloader.bin, wakey-firmware.bin, boot_app0.bin
--esptool  folder with the esptool release archives from github.com/espressif/esptool
           (esptool-vX-windows-amd64.zip, -macos-arm64.tar.gz, -macos-amd64.tar.gz,
            -linux-amd64.tar.gz, -linux-aarch64.tar.gz, -linux-armv7.tar.gz)

Output:
  dist/wakey-flasher-windows.zip, -macos.zip, -linux.zip   offline flashers
  dist/site/                                               project page + web flasher (GitHub Pages)
"""
import argparse
import glob
import json
import os
import re
import shutil
import tarfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLASHER = os.path.join(ROOT, "flasher")
IMAGES = ["wakey-factory.bin", "wakey-bootloader.bin", "wakey-firmware.bin", "boot_app0.bin"]
PACKAGES = {
    "windows": {"arches": ["windows-amd64"], "scripts": ["flash.bat"]},
    "macos": {"arches": ["macos-arm64", "macos-amd64"], "scripts": ["flash.command", "flash.sh"]},
    "linux": {"arches": ["linux-amd64", "linux-aarch64", "linux-armv7"], "scripts": ["flash.sh"]},
}


def version_from_source():
    with open(os.path.join(ROOT, "src", "web.h")) as f:
        return re.search(r'WAKEY_VERSION\s+"([^"]+)"', f.read()).group(1)


def esptool_files(archive_dir, arch):
    """Yield (name_in_zip, bytes, executable) for esptool + its LICENSE from one release archive."""
    hits = glob.glob(os.path.join(archive_dir, f"esptool-*-{arch}.*"))
    if not hits:
        raise SystemExit(f"esptool archive for {arch} not found in {archive_dir}")
    path = hits[0]
    want = {"esptool", "esptool.exe", "LICENSE"}
    if path.endswith(".zip"):
        with zipfile.ZipFile(path) as z:
            for n in z.namelist():
                if os.path.basename(n) in want:
                    yield f"esptool-{arch}/{os.path.basename(n)}", z.read(n), n.endswith(".exe")
    else:
        with tarfile.open(path) as t:
            for m in t.getmembers():
                if m.isfile() and os.path.basename(m.name) in want:
                    yield f"esptool-{arch}/{os.path.basename(m.name)}", t.extractfile(m).read(), os.path.basename(m.name) == "esptool"


def add(z, name, data, exe=False):
    info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = (0o100755 if exe else 0o100644) << 16
    info.create_system = 3  # unix, so permissions survive
    z.writestr(info, data)


def build_zip(osname, cfg, images, esptool_dir, out, version):
    top = f"wakey-flasher-{osname}"
    path = os.path.join(out, f"{top}.zip")
    esptool_tag = os.path.basename(glob.glob(os.path.join(esptool_dir, "esptool-v*"))[0]).split("-")[1]
    with zipfile.ZipFile(path, "w") as z:
        for s in cfg["scripts"]:
            data = open(os.path.join(FLASHER, s), "rb").read()
            if s.endswith(".bat"):
                data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            add(z, f"{top}/{s}", data, exe=not s.endswith(".bat"))
        readme = open(os.path.join(FLASHER, "README.txt")).read()
        readme = readme.replace("esptool by Espressif Systems (GPL-2.0), unmodified:",
                                f"esptool {esptool_tag} by Espressif Systems (GPL-2.0), unmodified.\nSource code:")
        readme = f"Wakey {version}\n\n" + readme
        add(z, f"{top}/README.txt", readme.replace("\n", "\r\n" if osname == "windows" else "\n").encode())
        for img in IMAGES:
            add(z, f"{top}/{img}", open(os.path.join(images, img), "rb").read())
        for arch in cfg["arches"]:
            for name, data, exe in esptool_files(esptool_dir, arch):
                add(z, f"{top}/{name}", data, exe)
    print(f"  {path}  ({os.path.getsize(path) / 1e6:.1f} MB)")


def build_site(images, out, version):
    site = os.path.join(out, "site")
    os.makedirs(site, exist_ok=True)
    shutil.copy(os.path.join(FLASHER, "web", "index.html"), site)
    shutil.copy(os.path.join(ROOT, "hardware", "wiring.svg"), site)
    # Serve every image, including wakey-littlefs.bin, so the OTA update page can link them.
    for img in IMAGES + ["wakey-littlefs.bin"]:
        src = os.path.join(images, img)
        if os.path.exists(src):
            shutil.copy(src, site)
    common = {"name": "Wakey", "version": version, "new_install_prompt_erase": False, "new_install_improv_wait_time": 0}
    full = dict(common, builds=[{"chipFamily": "ESP32-S3", "parts": [{"path": "wakey-factory.bin", "offset": 0}]}])
    upd = dict(common, builds=[{"chipFamily": "ESP32-S3", "parts": [
        {"path": "wakey-bootloader.bin", "offset": 0x0},
        {"path": "boot_app0.bin", "offset": 0xE000}, {"path": "wakey-firmware.bin", "offset": 0x10000}]}])
    json.dump(full, open(os.path.join(site, "manifest.json"), "w"), indent=2)
    json.dump(upd, open(os.path.join(site, "manifest-update.json"), "w"), indent=2)
    open(os.path.join(site, ".nojekyll"), "w").close()
    print(f"  {site}/")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--images", required=True)
    ap.add_argument("--esptool", required=True)
    ap.add_argument("--out", default="dist")
    ap.add_argument("--version", default=None)
    ap.add_argument("--only", choices=list(PACKAGES), action="append", help="build only these OS zips")
    a = ap.parse_args()
    version = a.version or version_from_source()
    for img in IMAGES:
        if not os.path.isfile(os.path.join(a.images, img)):
            raise SystemExit(f"missing {img} in {a.images}")
    os.makedirs(a.out, exist_ok=True)
    print(f"Wakey {version}")
    for osname, cfg in PACKAGES.items():
        if not a.only or osname in a.only:
            build_zip(osname, cfg, a.images, a.esptool, a.out, version)
    build_site(a.images, a.out, version)


if __name__ == "__main__":
    main()
