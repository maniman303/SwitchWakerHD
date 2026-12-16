#!/usr/bin/env python3
"""Unit check for per-function inline caps (inline_caps.txt parsing and sanity)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fork_passes


class InlineCapsTests(unittest.TestCase):
    def test_parse_ignores_comments(self):
        caps = fork_passes.parse_inline_caps("# comment\n0281A310 128 # big\n\n028F5564 80\n")
        self.assertEqual(caps, {0x0281A310: 128, 0x028F5564: 80})

    def test_repo_file_values(self):
        caps = fork_passes.load_inline_caps()
        self.assertGreaterEqual(len(caps), 1)
        for addr, cap in caps.items():
            self.assertTrue(0x02000000 <= addr <= 0x02FFFFFF)
            self.assertGreater(cap, fork_passes.INLINE_MAX_INSNS)


if __name__ == "__main__":
    unittest.main()
