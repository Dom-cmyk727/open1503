#!/usr/bin/env python3
"""Tests of tools/ai/check_ai_constants.py on hand-written diffs."""
from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_ai_constants as cac  # noqa: E402

HEAD = "diff --git a/src/sim/src/ai_engine.cpp b/src/sim/src/ai_engine.cpp\n" \
       "--- a/src/sim/src/ai_engine.cpp\n+++ b/src/sim/src/ai_engine.cpp\n"


class CheckTest(unittest.TestCase):
    def test_new_number_fails(self):
        hits = cac.check(HEAD + "@@ -10,0 +11 @@\n+    if (x < 42u) {\n", [])
        self.assertEqual(len(hits), 1)
        self.assertIn("new number 42", hits[0])

    def test_moved_number_passes(self):
        d = HEAD + "@@ -10 +10 @@\n-    if (x < 42u) {\n+    if (y < 42u) {\n"
        self.assertEqual(cac.check(d, []), [])

    def test_documented_constant_passes(self):
        d = HEAD + ("@@ -5,0 +6,4 @@\n+/// Ticks per game minute.\n"
                    "+constexpr std::uint64_t kTicksPerMinute = 30000u;\n"
                    "+constexpr std::uint64_t kWar = 40u * kTicksPerMinute;\n+\n")
        self.assertEqual(cac.check(d, []), [])

    def test_undocumented_constant_fails(self):
        d = HEAD + "@@ -5,0 +6 @@\n+constexpr int kFoo = 77;\n"
        hits = cac.check(d, [])
        self.assertTrue(any("kFoo" in h for h in hits))
        self.assertTrue(any("new number 77" in h for h in hits))

    def test_plain_comment_does_not_document(self):
        d = HEAD + "@@ -5,0 +6,2 @@\n+// just a note\n+constexpr int kFoo = 77;\n"
        self.assertTrue(cac.check(d, []))

    def test_allowlist_entry(self):
        entries = [("77", "src/sim/src/ai_engine.cpp")]
        d = HEAD + "@@ -10,0 +11 @@\n+    if (x < 77) {\n"
        self.assertEqual(cac.check(d, entries), [])

    def test_comment_numbers_ignored(self):
        d = HEAD + "@@ -10,0 +11 @@\n+    run(); // every 120 s\n"
        self.assertEqual(cac.check(d, []), [])


if __name__ == "__main__":
    unittest.main()
