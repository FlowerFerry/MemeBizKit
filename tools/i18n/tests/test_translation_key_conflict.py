"""Regression tests for R27: extractor, check and import must share the
runtime catalog key rule.

The runtime catalog stores one entry per (lang, ctx, msgid); a plural entry is
the same key as a singular entry with the same ctx/msgid, with forms 0..n-1.
The extractor, check and import paths therefore have to diagnose entries that
define the same ctx+msgid with different plural shapes, with source locations,
independent of entry order.

Run from the repository root:

    python -m unittest discover -s tools/i18n/tests -v
"""

import os
import sqlite3
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
I18N = os.path.dirname(HERE)
TOOL = os.path.join(I18N, "i18n_tool.py")
sys.path.insert(0, I18N)

from po_file import read_po

HEADER = ('msgid ""\n'
          'msgstr ""\n'
          '"Language: en\\n"\n'
          '"Content-Type: text/plain; charset=UTF-8\\n"\n'
          '\n')

SINGULAR = ('#: a.cpp:10\n'
            'msgid "File"\n'
            'msgstr "文件"\n')

PLURAL = ('#: a.cpp:20\n'
          'msgid "File"\n'
          'msgid_plural "Files"\n'
          'msgstr[0] "文件"\n'
          'msgstr[1] "文件们"\n')


class TranslationKeyConflictTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, text):
        path = os.path.join(self.tmp.name, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return path

    def run_tool(self, *args):
        return subprocess.run([sys.executable, TOOL] + list(args),
                              capture_output=True, text=True)

    def rows(self, db):
        conn = sqlite3.connect(db)
        try:
            return conn.execute(
                "SELECT lang, ctx, msgid, form, msgstr FROM i18n_message "
                "ORDER BY lang, ctx, msgid, form"
            ).fetchall()
        finally:
            conn.close()

    def extract(self, source):
        self.write("src/case.cpp", source)
        pot = os.path.join(self.tmp.name, "messages.pot")
        result = self.run_tool(
            "extract", "--base-dir", self.tmp.name,
            "--sources", "src", "-o", pot)
        return result, pot

    def assert_conflict(self, result, *locations):
        self.assertNotEqual(result.returncode, 0,
                            "expected a conflict error, got success:\n"
                            + result.stdout + result.stderr)
        text = result.stdout + "\n" + result.stderr
        self.assertIn("conflict", text.lower())
        self.assertIn("File", text)
        for loc in locations:
            self.assertIn(loc, text)

    # ------------------------------------------------------------------
    # Extractor: same ctx+msgid with different plural definitions conflicts
    # ------------------------------------------------------------------

    def test_extract_reports_singular_plural_conflict_with_locations(self):
        result, _ = self.extract(
            'void f() {\n'
            '    tr("File");\n'
            '    tr_n("File", "Files", 2);\n'
            '}\n')
        self.assert_conflict(result, "case.cpp:2", "case.cpp:3")

    def test_extract_reports_conflicting_plural_definitions(self):
        result, _ = self.extract(
            'void f() {\n'
            '    tr_n("File", "Files", 2);\n'
            '    tr_n("File", "Documents", 2);\n'
            '}\n')
        self.assert_conflict(result, "case.cpp:2", "case.cpp:3")

    def test_extract_reports_contextual_plural_conflict(self):
        result, _ = self.extract(
            'void f() {\n'
            '    tr_ctx("menu", "File");\n'
            '    tr_ctx_n("menu", "File", "Files", 2);\n'
            '}\n')
        self.assert_conflict(result, "case.cpp:2", "case.cpp:3")

    def test_extract_allows_same_msgid_in_different_contexts(self):
        result, pot = self.extract(
            'void f() {\n'
            '    tr("File");\n'
            '    tr_ctx("menu", "File");\n'
            '    tr_n("Open", "Opens", 2);\n'
            '    tr_n("Open", "Opens", 2);\n'
            '}\n')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        entries = [e for e in read_po(pot) if not e.is_header]
        keys = sorted((e.ctx, e.msgid, e.msgid_plural) for e in entries)
        self.assertEqual(keys, [
            ("", "File", None),
            ("", "Open", "Opens"),
            ("menu", "File", None),
        ])

    # ------------------------------------------------------------------
    # check: conflict diagnostic is order independent
    # ------------------------------------------------------------------

    def test_check_conflict_is_order_independent(self):
        po = os.path.join(self.tmp.name, "conflict.po")
        self.write("conflict.po", HEADER + SINGULAR + "\n" + PLURAL)
        first = self.run_tool("check", "--po", po)
        self.assert_conflict(first, "a.cpp:10", "a.cpp:20")

        self.write("conflict.po", HEADER + PLURAL + "\n" + SINGULAR)
        second = self.run_tool("check", "--po", po)
        self.assert_conflict(second, "a.cpp:10", "a.cpp:20")

        self.assertEqual(
            (first.returncode, first.stdout, first.stderr),
            (second.returncode, second.stdout, second.stderr))

    def test_check_allows_same_msgid_in_different_contexts(self):
        ctx_singular = ('#: a.cpp:10\n'
                        'msgctxt "menu"\n'
                        'msgid "File"\n'
                        'msgstr "菜单文件"\n')
        po = self.write("ctx_ok.po",
                        HEADER + ctx_singular + "\n" + PLURAL)
        check = self.run_tool("check", "--po", po)
        self.assertEqual(check.returncode, 0, check.stdout + check.stderr)
        self.assertIn("translated: 2", check.stdout)

    # ------------------------------------------------------------------
    # import: conflict diagnostic is order independent and writes nothing
    # ------------------------------------------------------------------

    def test_import_conflict_is_order_independent_and_leaves_db_unchanged(self):
        db = os.path.join(self.tmp.name, "catalog.db")
        seed = self.write("seed.po",
                          HEADER + '#: a.cpp:1\nmsgid "Open"\nmsgstr "打开"\n')
        r = self.run_tool("import", "--po", seed, "--db", db, "--lang", "en")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        before = self.rows(db)
        self.assertEqual(before, [("en", "", "Open", 0, "打开")])

        po = os.path.join(self.tmp.name, "conflict.po")
        self.write("conflict.po", HEADER + SINGULAR + "\n" + PLURAL)
        first = self.run_tool("import", "--po", po, "--db", db, "--lang", "en")
        self.assert_conflict(first, "a.cpp:10", "a.cpp:20")
        self.assertEqual(self.rows(db), before)

        self.write("conflict.po", HEADER + PLURAL + "\n" + SINGULAR)
        second = self.run_tool("import", "--po", po, "--db", db, "--lang", "en")
        self.assert_conflict(second, "a.cpp:10", "a.cpp:20")
        self.assertEqual(self.rows(db), before)

        self.assertEqual(
            (first.returncode, first.stdout, first.stderr),
            (second.returncode, second.stdout, second.stderr))

    def test_import_allows_same_msgid_in_different_contexts(self):
        ctx_singular = ('#: a.cpp:10\n'
                        'msgctxt "menu"\n'
                        'msgid "File"\n'
                        'msgstr "菜单文件"\n')
        po = self.write("ctx_ok.po",
                        HEADER + ctx_singular + "\n" + PLURAL)
        db = os.path.join(self.tmp.name, "catalog.db")
        r = self.run_tool("import", "--po", po, "--db", db, "--lang", "en")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.rows(db), [
            ("en", "", "File", 0, "文件"),
            ("en", "", "File", 1, "文件们"),
            ("en", "menu", "File", 0, "菜单文件"),
        ])


if __name__ == "__main__":
    unittest.main()
