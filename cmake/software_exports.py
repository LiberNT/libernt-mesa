# SPDX-License-Identifier: MIT
"""Generate PE forwarders and the core's exports from the actual driver DEFs."""

import re
import sys
from pathlib import Path


def exports(path):
    for line in path.read_text(encoding="utf-8").splitlines():
        name = line.partition(";")[0].strip()
        if not name or name == "EXPORTS" or name.startswith("LIBRARY "):
            continue
        if not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name):
            raise ValueError(f"{path}: unsupported export syntax: {name}")
        yield name


def main(directory, *args):
    # lld sets the Thumb bit on an ARM forwarder's name RVA unless the export is DATA.
    suffix = ""
    if args and args[0] == "--data-forwarders":
        suffix = " DATA"
        args = args[1:]
    output = Path(directory)
    output.mkdir(parents=True, exist_ok=True)
    core = {"MesaSwWglMain"}
    drivers = {}
    for driver, source in zip(args[:4], args[4:]):
        names = list(exports(Path(source)))
        if not names or len(names) != len(set(names)) or core.intersection(names):
            raise ValueError(f"{source}: empty or conflicting exports")
        core.update(names)
        drivers[driver] = [f"{name}=mesa_swcore.{name}{suffix}" for name in names]
    drivers["mesa_swcore"] = sorted(core)
    for driver, names in drivers.items():
        (output / f"{driver}.def").write_text("EXPORTS\n" + "\n".join(names) + "\n",
                                            encoding="ascii")


if __name__ == "__main__":
    main(*sys.argv[1:])
