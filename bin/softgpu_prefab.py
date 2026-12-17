#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Package one native BasicRender ABI without touching its unstripped binaries."""

import argparse
import hashlib
import json
import subprocess
import tempfile
import zipfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def git(*args):
    return subprocess.check_output(["git", "-C", ROOT, *args], text=True).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--release", required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--llvm-version", required=True)
    parser.add_argument("--llvm-license", type=Path, required=True)
    parser.add_argument("--directx-license", type=Path, required=True)
    parser.add_argument("--strip", required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("drivers", type=Path, nargs=5)
    args = parser.parse_args()

    files = {}
    manifest = {
        "layout": "swcore-v1",
        "release": args.release,
        "arch": args.arch,
        "mesa_version": (ROOT / "VERSION").read_text().strip(),
        "mesa_commit": git("rev-parse", "HEAD"),
        "mesa_dirty": bool(git("status", "--porcelain")),
        "llvm_version": args.llvm_version,
        "files": files,
    }
    inputs = {
        "system32/lvp_icd.json": args.manifest,
        "licenses/Mesa-LICENSE.rst": ROOT / "docs/license.rst",
        "licenses/LLVM-LICENSE.TXT": args.llvm_license,
        "licenses/DirectX-Headers-LICENSE.txt": args.directx_license,
    }
    for path in (ROOT / "licenses").rglob("*"):
        if path.is_file():
            inputs["licenses/mesa/" + path.relative_to(ROOT / "licenses").as_posix()] = path

    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        for dll in args.drivers:
            target = Path(tmp) / dll.name
            subprocess.run([args.strip, "--strip-all", "-o", target, dll], check=True)
            inputs["system32/" + dll.name] = target
        archive = Path(tmp) / args.output.name
        with zipfile.ZipFile(archive, "w") as package:
            for name, path in sorted(inputs.items()):
                data = path.read_bytes()
                files[name] = hashlib.sha256(data).hexdigest()
                package.writestr(zipfile.ZipInfo(name), data, zipfile.ZIP_DEFLATED)
            package.writestr(zipfile.ZipInfo("payload.json"),
                             json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        archive.replace(args.output)
    print(args.output, hashlib.sha256(args.output.read_bytes()).hexdigest())


if __name__ == "__main__":
    main()
