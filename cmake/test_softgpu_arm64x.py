# SPDX-License-Identifier: MIT
"""Check both views of an unstripped ARM64X prefab."""

import re
import subprocess
import sys
import unittest
from pathlib import Path


class Arm64X(unittest.TestCase):
    def test_lavapipe(self):
        symbols = subprocess.check_output(["llvm-nm", hybrid / "mesa_swcore.dll"], text=True)
        for name in ("CreateInstance", "DestroyInstance", "GetInstanceProcAddr", "CreateDevice"):
            with self.subTest(name=name):
                self.assertEqual(set(re.findall(rf" T (#?lvp_{name})$", symbols, re.M)),
                                 {f"lvp_{name}", f"#lvp_{name}"})

    def test_exports(self):
        names = set()
        for dll in ("softgpud3d", "softgpud3d12", "mesa_llvmpipe", "vulkan_lvp", "mesa_swcore"):
            output = subprocess.check_output(["llvm-readobj", "--coff-exports", hybrid / f"{dll}.dll"],
                                             text=True)
            native, ec = output.split("HybridObject {")
            pattern = r"Ordinal: (\d+)\s+Name: (\S+)(?:\s+ForwardedTo: (\S+))?"
            exports = re.findall(pattern, native)
            self.assertTrue(exports, dll)
            self.assertEqual(exports, re.findall(pattern, ec), dll)
            if dll == "mesa_swcore":
                self.assertEqual({name for _, name, _ in exports}, names | {"MesaSwWglMain"})
            else:
                for _, name, target in exports:
                    self.assertEqual(target, f"mesa_swcore.{name}")
                    names.add(name)


if __name__ == "__main__":
    hybrid = Path(sys.argv.pop(1)) / "arm64x"
    unittest.main()
