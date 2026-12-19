# SPDX-License-Identifier: MIT
"""Check incremental version generation in a configured LiberNT Mesa build."""

import os
import subprocess
import sys
import unittest
from pathlib import Path


class MesaRevision(unittest.TestCase):
    def test_incremental_revision(self):
        header = Path(build) / "src/git_sha1.h"
        command = ["cmake", "--build", build, "--target", "mesa_generated"]
        self.addCleanup(subprocess.run, command, check=True)
        for revision in ("0123456789", "abcdef1234"):
            env = dict(os.environ, MESA_GIT_SHA1_OVERRIDE=revision)
            subprocess.run(command, env=env, check=True)
            self.assertIn(f"(git-{revision})", header.read_text())
        timestamp = header.stat().st_mtime_ns
        subprocess.run(command, env=env, check=True)
        self.assertEqual(header.stat().st_mtime_ns, timestamp)


if __name__ == "__main__":
    build = sys.argv.pop(1)
    unittest.main()
