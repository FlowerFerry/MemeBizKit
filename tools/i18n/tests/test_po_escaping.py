"""Regression tests for PO escaping and UTF-8 BOM handling.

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
sys.path.insert(0, I18N)

from po_file import _escape, _unescape, PoEntry, read_po, write_po

CASES = [
    "plain",
    "\\n",          # backslash + n
    "\\t",          # backslash + t
    "C:\\temp",     # backslash + t inside a path
    'a"b',
    "line1\nline2",  # real newline
    "tab\there",     # real tab
    "\\",           # single backslash
    "\\\\",         # two backslashes
    '\\"',          # backslash + quote
    "\\x",          # unknown escape is preserved
]


class EscapingTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def test_escape_unescape_is_reversible(self):
        for value in CASES:
            with self.subTest(value=value):
                self.assertEqual(_unescape(_escape(value)), value)

    def test_file_round_trip_preserves_msgid_and_msgstr(self):
        out = os.path.join(self.tmp.name, "roundtrip.po")
        entries = [PoEntry(msgid=v, msgstr=v) for v in CASES]
        write_po(out, entries, source_lang="en", target_lang="zh-CN", project="test")
        with open(out, "rb") as f:
            self.assertNotEqual(f.read(3), b"\xef\xbb\xbf")
        back = [e for e in read_po(out) if not e.is_header]
        self.assertEqual([e.msgid for e in back], CASES)
        self.assertEqual([e.msgstr for e in back], CASES)


class BomTests(unittest.TestCase):
    TEXT = 'msgid "Open"\nmsgstr "打开"\n'

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.tool = os.path.join(I18N, "i18n_tool.py")
        self.bom = os.path.join(self.tmp.name, "bom.po")
        self.plain = os.path.join(self.tmp.name, "plain.po")
        data = self.TEXT.encode("utf-8")
        with open(self.bom, "wb") as f:
            f.write(b"\xef\xbb\xbf" + data)
        with open(self.plain, "wb") as f:
            f.write(data)

    def tearDown(self):
        self.tmp.cleanup()

    def test_bom_before_first_msgid_is_ignored(self):
        entries = read_po(self.bom)
        self.assertEqual(len(entries), 1)
        self.assertFalse(entries[0].is_header)
        self.assertEqual(entries[0].msgid, "Open")
        self.assertEqual(entries[0].msgstr, "打开")

    def test_without_bom_is_the_control(self):
        entries = read_po(self.plain)
        self.assertEqual([e.msgid for e in entries], ["Open"])

    def test_check_counts_the_entry_after_bom(self):
        r = subprocess.run([sys.executable, self.tool, "check", "--po", self.bom],
                           capture_output=True, text=True)
        self.assertIn("total entries: 1", r.stdout)
        self.assertEqual(r.returncode, 0)

    def test_import_writes_the_entry_after_bom(self):
        db = os.path.join(self.tmp.name, "catalog.db")
        r = subprocess.run([sys.executable, self.tool, "import", "--po", self.bom,
                            "--db", db, "--lang", "zh_CN"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        self.assertIn("entries written: 1", r.stdout)
        conn = sqlite3.connect(db)
        try:
            rows = conn.execute("SELECT lang, msgid, msgstr FROM i18n_message").fetchall()
        finally:
            conn.close()
        self.assertEqual(rows, [("zh-CN", "Open", "打开")])

    def test_bom_with_header_keeps_language(self):
        text = ('msgid ""\nmsgstr ""\n'
                '"Language: zh_CN\\n"\n'
                '"Content-Type: text/plain; charset=UTF-8\\n"\n'
                '\n#: a.cpp:1\nmsgid "Open"\nmsgstr "打开"\n')
        path = os.path.join(self.tmp.name, "bom_header.po")
        with open(path, "wb") as f:
            f.write(b"\xef\xbb\xbf" + text.encode("utf-8"))
        entries = read_po(path)
        self.assertEqual(len(entries), 2)
        self.assertTrue(entries[0].is_header)
        self.assertIn("Language: zh_CN", entries[0].msgstr)
        self.assertEqual(entries[1].msgid, "Open")


if __name__ == "__main__":
    unittest.main()
