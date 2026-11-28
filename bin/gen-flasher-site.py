#!/usr/bin/env python3
"""Assemble the GitHub Pages web flasher from build_firmware.yml release artifacts.

usage: gen-flasher-site.py --page flasher/index.html --ewt <esp-web-tools dist/web> --out site <artifact-dir>...

Each artifact dir holds one target's firmware-*.mt.json plus the binaries it names.
Writes an ESP Web Tools manifest pair per target (full install, app-only update)
and a builds.json index the page reads.
"""

import argparse
import json
import shutil
import sys
from pathlib import Path

CHIP_FAMILY = {
    "esp32": "ESP32",
    "esp32s3": "ESP32-S3",
    "esp32c3": "ESP32-C3",
    "esp32c6": "ESP32-C6",
}


def part_offset(manifest, name):
    for part in manifest.get("part", []):
        if part.get("name") == name:
            return int(str(part["offset"]), 0)
    raise SystemExit(
        f"{manifest['platformioTarget']}: no '{name}' partition in manifest"
    )


def build_target(src, out):
    found = sorted(src.glob("firmware-*.mt.json"))
    if len(found) != 1:
        raise SystemExit(f"{src}: expected one firmware-*.mt.json, found {len(found)}")
    manifest = json.loads(found[0].read_text())
    target = manifest["platformioTarget"]
    chip = CHIP_FAMILY.get(manifest["mcu"])
    if chip is None:
        raise SystemExit(f"{target}: unsupported mcu {manifest['mcu']}")

    files = {f["name"]: f for f in manifest["files"]}
    factory = next((n for n in files if n.endswith(".factory.bin")), None)
    by_part = {f["part_name"]: n for n, f in files.items() if "part_name" in f}
    for need in ("app0", "app1", "spiffs"):
        if need not in by_part:
            raise SystemExit(f"{target}: manifest names no file for partition '{need}'")
    if factory is None:
        raise SystemExit(f"{target}: manifest names no factory image")

    dest = out / target
    dest.mkdir(parents=True, exist_ok=True)
    for name in (factory, by_part["app0"], by_part["app1"], by_part["spiffs"]):
        if not (src / name).is_file():
            raise SystemExit(f"{target}: {name} is in the manifest but not in {src}")
        shutil.copy2(src / name, dest / name)

    def write(kind, parts):
        doc = {
            "name": f"Pager firmware ({target})",
            "version": manifest["version"],
            "new_install_prompt_erase": True,
            "builds": [{"chipFamily": chip, "parts": parts}],
        }
        (dest / f"{kind}.json").write_text(json.dumps(doc, indent=2) + "\n")

    write(
        "install",
        [
            {"path": factory, "offset": 0},
            {"path": by_part["app1"], "offset": part_offset(manifest, "app1")},
            {"path": by_part["spiffs"], "offset": part_offset(manifest, "spiffs")},
        ],
    )
    write(
        "update", [{"path": by_part["app0"], "offset": part_offset(manifest, "app0")}]
    )

    return {
        "target": target,
        "version": manifest["version"],
        "build_epoch": manifest.get("build_epoch"),
        "has_mui": bool(manifest.get("has_mui")),
        "bytes": files[by_part["app0"]]["bytes"],
        "ota_file": f"{target}/{by_part['app0']}",
        "install": f"{target}/install.json",
        "update": f"{target}/update.json",
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--page", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--ewt", required=True, type=Path)
    ap.add_argument("--commit", default="")
    ap.add_argument("artifacts", nargs="+", type=Path)
    args = ap.parse_args()

    args.out.mkdir(parents=True, exist_ok=True)
    builds = [build_target(src, args.out) for src in args.artifacts]
    # The LVGL build is the one the page should offer first.
    builds.sort(key=lambda b: (not b["has_mui"], b["target"]))
    (args.out / "builds.json").write_text(
        json.dumps({"commit": args.commit, "builds": builds}, indent=2) + "\n"
    )
    shutil.copy2(args.page, args.out / "index.html")
    if not (args.ewt / "install-button.js").is_file():
        raise SystemExit(f"{args.ewt}: no install-button.js")
    shutil.copytree(args.ewt, args.out / "esp-web-tools", dirs_exist_ok=True)
    (args.out / ".nojekyll").touch()
    print(f"wrote {len(builds)} target(s) to {args.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
