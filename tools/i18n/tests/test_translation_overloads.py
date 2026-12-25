"""Regression tests for R28: overload layout for the public translation API.

The public C++ API fixes the overload layout by function name and argument
count:
    tr:        1 -> (msgid)                   2 -> (tag, msgid)
    tr_ctx:    2 -> (ctx, msgid)              3 -> (tag, ctx, msgid)
    tr_n:      3 -> (msgid, plural, n)        4 -> (tag, msgid, plural, n)
    tr_ctx_n:  4 -> (ctx, msgid, plural, n)   5 -> (tag, ctx, msgid, plural, n)

The tag slot may be any expression (a runtime locale variable is fine), but
ctx, msgid and msgid_plural must be explicit literals. Calls that cannot be
reliably parsed stay in the dynamic-call diagnostics and create no entry.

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


class OverloadTestCase(unittest.TestCase):
    def extract(self, text):
        stats = ExtractStats()
        entries = {}
        extract_from_tokens(
            tokenize(text.encode("utf-8")), "case.cpp", FUNCS, entries, stats
        )
        return stats, entries

    @staticmethod
    def text(value):
        return None if value is None else value.decode("utf-8")

    def keys(self, entries):
        return sorted((e.ctx, self.text(e.msgid), self.text(e.msgid_plural))
                      for e in entries.values())

    def assert_extracted(self, text, expected):
        stats, entries = self.extract(text)
        self.assertEqual(stats.dynamic, [], stats.dynamic)
        self.assertEqual(stats.calls, len(expected))
        self.assertEqual(self.keys(entries), sorted(expected))
        return entries

    def assert_dynamic(self, text, snippet_part):
        stats, entries = self.extract(text)
        self.assertEqual(entries, {})
        self.assertEqual(stats.calls, 0)
        self.assertEqual(len(stats.dynamic), 1)
        path, line, snippet = stats.dynamic[0]
        self.assertEqual((path, line), ("case.cpp", 1))
        self.assertIn(snippet_part, snippet)


class TrOverloadTests(OverloadTestCase):
    def test_tr_without_language_tag(self):
        self.assert_extracted(
            'void f() { tr("Save"); }\n',
            [("", "Save", None)])

    def test_tr_with_language_tag_variable(self):
        self.assert_extracted(
            'void f() { tr(locale, "Save"); }\n',
            [("", "Save", None)])

    def test_tr_with_language_tag_expression(self):
        self.assert_extracted(
            'void f() { tr(make_tag("zh-CN"), "Save"); }\n',
            [("", "Save", None)])

    def test_tr_with_dynamic_msgid(self):
        self.assert_dynamic(
            'void f() { tr(locale, dynamic_id); }\n',
            'tr(locale,dynamic_id)')


class TrCtxOverloadTests(OverloadTestCase):
    def test_tr_ctx_without_language_tag(self):
        self.assert_extracted(
            'void f() { tr_ctx("menu", "Open"); }\n',
            [("menu", "Open", None)])

    def test_tr_ctx_with_language_tag(self):
        self.assert_extracted(
            'void f() { tr_ctx(locale, "menu", "Open"); }\n',
            [("menu", "Open", None)])

    def test_tr_ctx_dynamic_context_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx(ctx, "Save"); }\n',
            'tr_ctx(ctx,"Save")')

    def test_tr_ctx_dynamic_context_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx(locale, ctx, "Open"); }\n',
            'tr_ctx(locale,ctx,"Open")')

    def test_tr_ctx_dynamic_msgid_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx("menu", dynamic_id); }\n',
            'tr_ctx("menu",dynamic_id)')

    def test_tr_ctx_dynamic_msgid_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx(locale, "menu", dynamic_id); }\n',
            'tr_ctx(locale,"menu",dynamic_id)')


class TrNOverloadTests(OverloadTestCase):
    def test_tr_n_without_language_tag(self):
        self.assert_extracted(
            'void f() { tr_n("Unit", "Units", n); }\n',
            [("", "Unit", "Units")])

    def test_tr_n_with_language_tag(self):
        self.assert_extracted(
            'void f() { tr_n(locale, "Unit", "Units", n); }\n',
            [("", "Unit", "Units")])

    def test_tr_n_dynamic_plural_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_n("Apple", plural, n); }\n',
            'tr_n("Apple",plural,n)')

    def test_tr_n_dynamic_plural_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_n(locale, "Apple", plural, n); }\n',
            'tr_n(locale,"Apple",plural,n)')

    def test_tr_n_dynamic_msgid_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_n(dynamic_id, "Apples", n); }\n',
            'tr_n(dynamic_id,"Apples",n)')

    def test_tr_n_dynamic_msgid_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_n(locale, dynamic_id, "Apples", n); }\n',
            'tr_n(locale,dynamic_id,"Apples",n)')


class TrCtxNOverloadTests(OverloadTestCase):
    def test_tr_ctx_n_without_language_tag(self):
        self.assert_extracted(
            'void f() { tr_ctx_n("menu", "Unit", "Units", n); }\n',
            [("menu", "Unit", "Units")])

    def test_tr_ctx_n_with_language_tag(self):
        self.assert_extracted(
            'void f() { tr_ctx_n(locale, "menu", "Unit", "Units", n); }\n',
            [("menu", "Unit", "Units")])

    def test_tr_ctx_n_dynamic_context_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n(ctx, "Unit", "Units", n); }\n',
            'tr_ctx_n(ctx,"Unit","Units",n)')

    def test_tr_ctx_n_dynamic_context_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n(locale, ctx, "Unit", "Units", n); }\n',
            'tr_ctx_n(locale,ctx,"Unit","Units",n)')

    def test_tr_ctx_n_dynamic_plural_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n("menu", "Unit", plural, n); }\n',
            'tr_ctx_n("menu","Unit",plural,n)')

    def test_tr_ctx_n_dynamic_plural_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n(locale, "menu", "Unit", plural, n); }\n',
            'tr_ctx_n(locale,"menu","Unit",plural,n)')

    def test_tr_ctx_n_dynamic_msgid_without_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n("menu", dynamic_id, "Units", n); }\n',
            'tr_ctx_n("menu",dynamic_id,"Units",n)')

    def test_tr_ctx_n_dynamic_msgid_with_language_tag(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n(locale, "menu", dynamic_id, "Units", n); }\n',
            'tr_ctx_n(locale,"menu",dynamic_id,"Units",n)')


class OverloadArityTests(OverloadTestCase):
    def test_tr_n_without_count_is_dynamic(self):
        self.assert_dynamic(
            'void f() { tr_n("Unit", "Units"); }\n',
            'tr_n("Unit","Units")')

    def test_tr_ctx_n_without_count_is_dynamic(self):
        self.assert_dynamic(
            'void f() { tr_ctx_n("menu", "Unit", "Units"); }\n',
            'tr_ctx_n("menu","Unit","Units")')


if __name__ == "__main__":
    unittest.main()
