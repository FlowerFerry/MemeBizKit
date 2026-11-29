"""Regression tests for PO flag handling.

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

from po_file import read_po, write_po

PO_TEXT = '''msgid ""
msgstr ""
"Language: zh_CN\\n"
"Content-Type: text/plain; charset=UTF-8\\n"
"Content-Transfer-Encoding: 8bit\\n"

#: src/a.cpp:10
msgid "Open"
msgstr "打开"

#: src/a.cpp:11
#, fuzzy
msgid "Save"
msgstr "保存"
'''


class PoFlagsTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.po = os.path.join(self.tmp.name, "in.po")
        self._write(self.po, PO_TEXT)
        self.tool = os.path.join(I18N, "i18n_tool.py")

    def tearDown(self):
        self.tmp.cleanup()

    def _write(self, path, text):
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)

    def _entries(self, path):
        return {e.msgid: e for e in read_po(path) if not e.is_header}

    def test_read_parses_fuzzy_flag(self):
        entries = self._entries(self.po)
        self.assertEqual(entries["Save"].flags, ["fuzzy"])
        self.assertEqual(entries["Open"].flags, [])

    def test_write_round_trips_flags(self):
        out = os.path.join(self.tmp.name, "out.po")
        write_po(out, read_po(self.po), source_lang="en",
                 target_lang="zh-CN", project="test")
        with open(out, encoding="utf-8") as f:
            text = f.read()
        self.assertIn("#, fuzzy", text)
        again = self._entries(out)
        self.assertEqual(again["Save"].flags, ["fuzzy"])
        self.assertEqual(again["Save"].msgstr, "保存")
        self.assertEqual(again["Open"].flags, [])

    def test_read_keeps_multiple_flags(self):
        po = os.path.join(self.tmp.name, "multi.po")
        self._write(po, PO_TEXT.replace("#, fuzzy", "#, c-format, fuzzy"))
        self.assertEqual(self._entries(po)["Save"].flags, ["c-format", "fuzzy"])

    def test_check_counts_fuzzy_and_fails(self):
        r = subprocess.run([sys.executable, self.tool, "check", "--po", self.po],
                           capture_output=True, text=True)
        self.assertIn("fuzzy: 1", r.stdout)
        self.assertEqual(r.returncode, 1)

    def test_import_skips_fuzzy(self):
        db = os.path.join(self.tmp.name, "catalog.db")
        r = subprocess.run([sys.executable, self.tool, "import", "--po", self.po,
                            "--db", db, "--lang", "zh_CN"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        self.assertIn("fuzzy skipped: 1", r.stdout)
        conn = sqlite3.connect(db)
        try:
            rows = conn.execute(
                "SELECT msgid, msgstr FROM i18n_message ORDER BY msgid"
            ).fetchall()
        finally:
            conn.close()
        self.assertEqual(rows, [("Open", "打开")])


if __name__ == "__main__":
    unittest.main()
