# PROJECT:     LiberNT Mesa tests
# LICENSE:     MIT (https://spdx.org/licenses/MIT)
# PURPOSE:     Check the target selected from the LiberNT SDK without building LLVM
# COPYRIGHT:   Copyright 2026 LiberNT
# SPDX-License-Identifier: MIT

import subprocess
import tempfile
import unittest
from pathlib import Path


class SoftgpuSDK(unittest.TestCase):
    def check_target(self, arch, settings, expected, roots=":"):
        with tempfile.TemporaryDirectory() as directory:
            sdk = Path(directory)
            libs = sdk / "submodules/softgpu-sdk"
            libs.mkdir(parents=True)
            (libs / "libsynchronization.a").touch()
            (sdk / "CMakeCache.txt").write_text(f"ARCH:STRING={arch}\n{settings}\n")
            check = sdk / "check.cmake"
            check.write_text('include("${profile}")\n'
                             'foreach(p LIBERNT REACTOS)\n'
                             'message("${p}:${MESA_ARCH}:${${p}_SDK_ARCH}:${${p}_SDK_TRIPLE}:'
                             '${${p}_SDK_ARCH_FLAGS}")\n'
                             'message("${p}:${${p}_CLANG_LLVM_MINGW_ROOT}:${${p}_SDK_CXX_RUNTIME}")\n'
                             'endforeach()\n')
            profile = Path(__file__).with_name("softgpu-sdk.cmake").resolve()
            result = subprocess.run(["cmake", f"-DLIBERNT_BUILD_DIR={sdk}", f"-Dprofile={profile}",
                                     "-P", check], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            for prefix in ("LIBERNT", "REACTOS"):
                self.assertIn(f"{prefix}:{expected}", result.stderr.splitlines())
                self.assertIn(f"{prefix}:{roots}", result.stderr.splitlines())

    def test_arm64(self):
        self.check_target("arm64", "ARM64EC_RUNTIME:BOOL=OFF", "arm64:aarch64:aarch64-w64-mingw32:")
        self.check_target("arm64", "ARM64EC_RUNTIME:BOOL=ON", "arm64ec:arm64ec:arm64ec-w64-mingw32:")

    def test_arm(self):
        self.check_target("arm", "OARCH:STRING=armv7-a", "arm:arm:armv7-w64-mingw32:")

    def test_i386(self):
        self.check_target("i386", "OARCH:STRING=pentium4", "i386:i386:i686-w64-mingw32:-mlong-double-64")

    def test_toolchain_names(self):
        for prefix in ("LIBERNT", "REACTOS"):
            with self.subTest(prefix=prefix):
                self.check_target("amd64", f"{prefix}_CLANG_LLVM_MINGW_ROOT:PATH=/llvm\n"
                                  f"{prefix}_LIBCXX_ROOT:PATH=/runtime",
                                  "amd64:x86_64:x86_64-w64-mingw32:-mlong-double-64", "/llvm:/runtime")

    def test_riscv64(self):
        for isa in ("rv64gc", "rva22u64"):
            with self.subTest(isa=isa):
                self.check_target("riscv64", f"OARCH:STRING={isa}",
                                  f"riscv64:riscv64:riscv64-w64-mingw32:-march={isa} "
                                  "-mabi=lp64 -mcmodel=medany -mno-relax")


if __name__ == "__main__":
    unittest.main()
