"""Regression tests for the i18n C++ token extractor.

Run from the repository root:

    python -m unittest discover -s tools/i18n/tests -v
"""

import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from cpp_lexer import ExtractStats, extract_from_tokens, tokenize

FUNCS = {"tr", "tr_ctx", "tr_n", "tr_ctx_n"}


class DynamicCallTests(unittest.TestCase):
    def extract(self, text):
        stats = ExtractStats()
        entries = {}
        extract_from_tokens(
            tokenize(text.encode("utf-8")), "case.cpp", FUNCS, entries, stats
        )
        return stats, entries

    def test_dynamic_call_without_literal_is_recorded(self):
        stats, entries = self.extract('void f() { tr(dynamic_id); }\n')
        self.assertEqual(len(stats.dynamic), 1)
        path, line, snippet = stats.dynamic[0]
        self.assertEqual(path, "case.cpp")
        self.assertEqual(line, 1)
        self.assertIsInstance(snippet, str)
        self.assertIn("tr(dynamic_id)", snippet)
        self.assertEqual(stats.calls, 0)
        self.assertEqual(entries, {})

    def test_literal_after_runtime_tag_is_extracted(self):
        # 2-argument tr is tr(tag, msgid): an identifier or expression in the
        # tag slot does not make a literal msgid a dynamic call.
        stats, entries = self.extract('void f() { tr(lang, "Open"); }\n')
        self.assertEqual(stats.calls, 1)
        self.assertEqual(stats.dynamic, [])
        (ctx, msgid, plural), entry = next(iter(entries.items()))
        self.assertEqual((ctx, msgid, plural), ("", b"Open", None))
        self.assertEqual(entry.refs, [("case.cpp", 1)])

    def test_dynamic_call_with_literal_after_runtime_tag_does_not_crash(self):
        # Regression: snippet is already decoded by _decode(). Decoding it a
        # second time raised AttributeError and aborted the whole extract.
        stats, entries = self.extract(
            'void f() { tr_ctx(lang, ctx, "Open"); }\n')
        self.assertEqual(len(stats.dynamic), 1)
        path, line, snippet = stats.dynamic[0]
        self.assertEqual(path, "case.cpp")
        self.assertEqual(line, 1)
        self.assertIsInstance(snippet, str)
        self.assertIn('tr_ctx(lang,ctx,"Open")', snippet)
        self.assertEqual(stats.calls, 0)
        self.assertEqual(entries, {})

    def test_static_call_is_still_extracted(self):
        stats, entries = self.extract('void f() { tr("Save"); }\n')
        self.assertEqual(stats.calls, 1)
        self.assertEqual(len(entries), 1)
        (ctx, msgid, plural), entry = next(iter(entries.items()))
        self.assertEqual((ctx, msgid, plural), ("", b"Save", None))
        self.assertEqual(entry.refs, [("case.cpp", 1)])
        self.assertEqual(stats.dynamic, [])


if __name__ == "__main__":
    unittest.main()
