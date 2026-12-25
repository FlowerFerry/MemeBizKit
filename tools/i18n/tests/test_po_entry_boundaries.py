"""Regression tests for PO entry boundaries and parse errors (R26).

Run from the repository root:

    python -m unittest discover -s tools/i18n/tests -v
"""

import os
import re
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
          '"Content-Transfer-Encoding: 8bit\\n"\n')


class PoEntryBoundaryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, text):
        path = os.path.join(self.tmp.name, name)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return path

    def read_entries(self, path):
        return [e for e in read_po(path) if not e.is_header]

    def run_tool(self, *args):
        return subprocess.run([sys.executable, TOOL] + list(args),
                              capture_output=True, text=True)

    def import_po(self, po, db, *extra):
        return self.run_tool("import", "--po", po, "--db", db, *extra)

    def rows(self, db):
        conn = sqlite3.connect(db)
        try:
            return conn.execute(
                "SELECT lang, ctx, msgid, form, msgstr FROM i18n_message "
                "ORDER BY msgid, form"
            ).fetchall()
        finally:
            conn.close()

    def assert_parse_error(self, text, line):
        po = self.write("bad_parse.po", text)
        with self.assertRaises(ValueError) as cm:
            read_po(po)
        self.assertIn(f"line {line}", str(cm.exception))

    # ------------------------------------------------------------------
    # Entries without blank lines must still be parsed as separate entries
    # ------------------------------------------------------------------

    def test_entries_without_blank_lines_are_split(self):
        po = self.write("no_blank.po",
                        HEADER + '\n'
                        'msgid "A"\nmsgstr "a"\n'
                        'msgid "B"\nmsgstr "b"\n')
        entries = self.read_entries(po)
        self.assertEqual([(e.msgid, e.msgstr) for e in entries],
                         [("A", "a"), ("B", "b")])

    def test_header_and_first_entry_without_blank_line_are_split(self):
        po = self.write("header_glued.po", HEADER + 'msgid "A"\nmsgstr "a"\n')
        entries = read_po(po)
        self.assertEqual(len(entries), 2)
        self.assertTrue(entries[0].is_header)
        self.assertEqual((entries[1].msgid, entries[1].msgstr), ("A", "a"))

    def test_multiline_fields_then_next_entry_without_blank_line(self):
        po = self.write("multiline.po",
                        HEADER + '\n'
                        'msgid "line1\\n"\n'
                        '"line2"\n'
                        'msgstr "trans1\\n"\n'
                        '"trans2"\n'
                        'msgid "next"\n'
                        'msgstr "next-trans"\n')
        entries = self.read_entries(po)
        self.assertEqual(
            [(e.msgid, e.msgstr) for e in entries],
            [("line1\nline2", "trans1\ntrans2"), ("next", "next-trans")])

    def test_comment_block_between_entries_without_blank_line(self):
        po = self.write("comments.po",
                        HEADER + '\n'
                        'msgid "A"\nmsgstr "a"\n'
                        '#. note for B\n'
                        '#: b.cpp:5\n'
                        '#, fuzzy\n'
                        'msgid "B"\nmsgstr "b"\n')
        entries = self.read_entries(po)
        self.assertEqual([(e.msgid, e.msgstr) for e in entries],
                         [("A", "a"), ("B", "b")])
        self.assertEqual(entries[0].comment, "")
        self.assertEqual(entries[0].flags, [])
        self.assertEqual(entries[1].comment, "note for B")
        self.assertEqual(entries[1].locations, [("b.cpp", 5)])
        self.assertEqual(entries[1].flags, ["fuzzy"])

    # ------------------------------------------------------------------
    # check / import --prune must not lose entries written without blank lines
    # ------------------------------------------------------------------

    def test_removing_blank_lines_keeps_entries_for_check_and_prune(self):
        blank_po = self.write("blank.po",
                              HEADER + '\n'
                              'msgid "A"\nmsgstr "a"\n'
                              '\n'
                              'msgid "B"\nmsgstr "b"\n')
        no_blank_po = self.write("no_blank_full.po",
                                 HEADER + '\n'
                                 'msgid "A"\nmsgstr "a"\n'
                                 'msgid "B"\nmsgstr "b"\n')
        db = os.path.join(self.tmp.name, "catalog.db")

        r = self.import_po(blank_po, db, "--lang", "en")
        self.assertEqual(r.returncode, 0)
        self.assertEqual(self.rows(db), [
            ("en", "", "A", 0, "a"),
            ("en", "", "B", 0, "b"),
        ])

        check = self.run_tool("check", "--po", no_blank_po)
        self.assertEqual(check.returncode, 0)
        self.assertIn("total entries: 2", check.stdout)
        self.assertIn("translated: 2", check.stdout)

        r = self.import_po(no_blank_po, db, "--lang", "en", "--prune")
        self.assertEqual(r.returncode, 0)
        self.assertEqual(self.rows(db), [
            ("en", "", "A", 0, "a"),
            ("en", "", "B", 0, "b"),
        ])

    # ------------------------------------------------------------------
    # Duplicate fields and ambiguous boundaries are parse errors with line numbers
    # ------------------------------------------------------------------

    def test_duplicate_msgid_is_a_parse_error(self):
        self.assert_parse_error('msgid "A"\nmsgid "B"\nmsgstr "b"\n', 2)

    def test_duplicate_msgstr_is_a_parse_error(self):
        self.assert_parse_error('msgid "A"\nmsgstr "a"\nmsgstr "b"\n', 3)

    def test_duplicate_msgctxt_is_a_parse_error(self):
        self.assert_parse_error(
            'msgctxt "c1"\nmsgctxt "c2"\nmsgid "A"\nmsgstr "a"\n', 2)

    def test_msgctxt_after_msgid_is_a_parse_error(self):
        self.assert_parse_error('msgid "A"\nmsgctxt "c"\nmsgstr "a"\n', 2)

    # ------------------------------------------------------------------
    # Malformed string quoting is a parse error with a line number
    # ------------------------------------------------------------------

    def test_unterminated_quote_is_a_parse_error(self):
        self.assert_parse_error('msgid "Open\nmsgstr "打开"\n', 1)

    def test_single_quoted_string_is_a_parse_error(self):
        self.assert_parse_error("msgid 'Open'\nmsgstr \"打开\"\n", 1)

    def test_trailing_garbage_after_string_is_a_parse_error(self):
        self.assert_parse_error('msgid "Open" extra\nmsgstr "打开"\n', 1)

    def test_malformed_continuation_line_is_a_parse_error(self):
        self.assert_parse_error('msgid "A"\n"cont\nmsgstr "a"\n', 2)

    # ------------------------------------------------------------------
    # A PO file with parse errors must not modify an existing database
    # ------------------------------------------------------------------

    def test_parse_error_blocks_import_and_prune(self):
        db = os.path.join(self.tmp.name, "catalog.db")
        good = self.write("good.po",
                          HEADER + '\n'
                          'msgid "A"\nmsgstr "a"\n'
                          '\n'
                          'msgid "B"\nmsgstr "b"\n')
        r = self.import_po(good, db, "--lang", "en")
        self.assertEqual(r.returncode, 0)
        before = self.rows(db)
        self.assertEqual(len(before), 2)

        bad_text = HEADER + '\n' + 'msgid "A"\nmsgid "B"\nmsgstr "b"\n'
        bad_line = bad_text[:bad_text.index('msgid "B"')].count("\n") + 1
        bad = self.write("bad.po", bad_text)

        for extra in ((), ("--prune",)):
            r = self.import_po(bad, db, "--lang", "en", *extra)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn(f"line {bad_line}", r.stderr)
            self.assertEqual(self.rows(db), before)

        check = self.run_tool("check", "--po", bad)
        self.assertNotEqual(check.returncode, 0)
        self.assertIn(f"line {bad_line}", check.stderr)

    def test_quoted_error_blocks_import_without_touching_database(self):
        db = os.path.join(self.tmp.name, "catalog.db")
        good = self.write("good2.po",
                          HEADER + '\n' + 'msgid "A"\nmsgstr "a"\n')
        r = self.import_po(good, db, "--lang", "en")
        self.assertEqual(r.returncode, 0)
        before = self.rows(db)

        bad_text = HEADER + '\n' + 'msgid "B\nmsgstr "b"\n'
        bad_line = bad_text[:bad_text.index('msgid "B')].count("\n") + 1
        bad = self.write("bad_quote.po", bad_text)

        r = self.import_po(bad, db, "--lang", "en", "--prune")
        self.assertNotEqual(r.returncode, 0)
        self.assertTrue(re.search(r"line\s+%d" % bad_line, r.stderr))
        self.assertEqual(self.rows(db), before)


if __name__ == "__main__":
    unittest.main()
