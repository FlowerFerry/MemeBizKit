"""Regression tests for import/check plural and delete semantics.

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

RU_RULE = ("nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : "
           "n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);")


def ru_po(forms_block):
    return ('msgid ""\n'
            'msgstr ""\n'
            '"Language: ru\\n"\n'
            '"Content-Type: text/plain; charset=UTF-8\\n"\n'
            f'"Plural-Forms: {RU_RULE}\\n"\n'
            '\n'
            '#: a.cpp:1\n'
            'msgid "%d file"\n'
            'msgid_plural "%d files"\n'
            + forms_block)


def en_po(entries):
    return ('msgid ""\n'
            'msgstr ""\n'
            '"Language: en\\n"\n'
            '"Content-Type: text/plain; charset=UTF-8\\n"\n'
            '\n' + entries)


class ImportSyncTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, text):
        path = os.path.join(self.tmp.name, name)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        return path

    def run_tool(self, *args):
        return subprocess.run([sys.executable, TOOL] + list(args),
                              capture_output=True, text=True)

    def import_po(self, po, db, *extra):
        return self.run_tool("import", "--po", po, "--db", db, *extra)

    def rows(self, db):
        conn = sqlite3.connect(db)
        try:
            return conn.execute(
                "SELECT msgid, form, msgstr FROM i18n_message ORDER BY msgid, form"
            ).fetchall()
        finally:
            conn.close()

    def test_partial_plural_with_empty_forms_is_untranslated(self):
        po = self.write("ru_partial.po", ru_po(
            'msgstr[0] "%d файл"\nmsgstr[1] ""\nmsgstr[2] ""\n'))
        check = self.run_tool("check", "--po", po)
        self.assertIn("untranslated: 1", check.stdout)
        self.assertEqual(check.returncode, 1)

        db = os.path.join(self.tmp.name, "t.db")
        r = self.import_po(po, db, "--lang", "ru")
        self.assertEqual(r.returncode, 0)
        self.assertIn("entries written: 0", r.stdout)
        self.assertIn("entries skipped: 1", r.stdout)
        self.assertEqual(self.rows(db), [])

    def test_partial_plural_with_omitted_forms_is_untranslated(self):
        # The msgstr[1]/[2] lines are absent instead of empty: nplurals, not
        # the set of keys present in the file, decides completeness.
        po = self.write("ru_omitted.po", ru_po('msgstr[0] "%d файл"\n'))
        check = self.run_tool("check", "--po", po)
        self.assertIn("untranslated: 1", check.stdout)
        self.assertEqual(check.returncode, 1)

        db = os.path.join(self.tmp.name, "t.db")
        r = self.import_po(po, db, "--lang", "ru")
        self.assertEqual(r.returncode, 0)
        self.assertIn("entries written: 0", r.stdout)
        self.assertEqual(self.rows(db), [])

    def test_complete_plural_is_written(self):
        po = self.write("ru_full.po", ru_po(
            'msgstr[0] "%d файл"\n'
            'msgstr[1] "%d файла"\n'
            'msgstr[2] "%d файлов"\n'))
        check = self.run_tool("check", "--po", po)
        self.assertIn("translated: 1", check.stdout)
        self.assertEqual(check.returncode, 0)

        db = os.path.join(self.tmp.name, "t.db")
        r = self.import_po(po, db, "--lang", "ru")
        self.assertEqual(r.returncode, 0)
        self.assertIn("entries written: 1", r.stdout)
        self.assertEqual(self.rows(db), [
            ("%d file", 0, "%d файл"),
            ("%d file", 1, "%d файла"),
            ("%d file", 2, "%d файлов"),
        ])

    def test_empty_msgstr_removes_old_translation(self):
        db = os.path.join(self.tmp.name, "t.db")
        open_po = self.write("open.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n'))
        empty_po = self.write("empty.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr ""\n'))

        self.import_po(open_po, db, "--lang", "en")
        self.assertEqual(self.rows(db), [("Open", 0, "打开")])

        r = self.import_po(empty_po, db, "--lang", "en")
        self.assertIn("entries removed: 1", r.stdout)
        self.assertEqual(self.rows(db), [])

    def test_partial_plural_removes_old_translation(self):
        db = os.path.join(self.tmp.name, "t.db")
        full = self.write("ru_full.po", ru_po(
            'msgstr[0] "%d файл"\n'
            'msgstr[1] "%d файла"\n'
            'msgstr[2] "%d файлов"\n'))
        partial = self.write("ru_partial.po", ru_po('msgstr[0] "%d файл"\n'))

        self.import_po(full, db, "--lang", "ru")
        self.assertEqual(len(self.rows(db)), 3)

        r = self.import_po(partial, db, "--lang", "ru")
        self.assertIn("entries removed: 1", r.stdout)
        self.assertEqual(self.rows(db), [])

    def test_absent_entries_are_kept_without_prune(self):
        db = os.path.join(self.tmp.name, "t.db")
        both = self.write("both.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n\n'
            '#: a.cpp:11\nmsgid "Save"\nmsgstr "保存"\n'))
        only_open = self.write("open_only.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n'))

        self.import_po(both, db, "--lang", "en")
        self.import_po(only_open, db, "--lang", "en")
        self.assertEqual(self.rows(db), [
            ("Open", 0, "打开"),
            ("Save", 0, "保存"),
        ])

    def test_prune_removes_absent_entries(self):
        db = os.path.join(self.tmp.name, "t.db")
        both = self.write("both.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n\n'
            '#: a.cpp:11\nmsgid "Save"\nmsgstr "保存"\n'))
        only_open = self.write("open_only.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n'))

        self.import_po(both, db, "--lang", "en")
        r = self.import_po(only_open, db, "--lang", "en", "--prune")
        self.assertIn("rows pruned: 1", r.stdout)
        self.assertEqual(self.rows(db), [("Open", 0, "打开")])

    def test_reimport_is_idempotent(self):
        db = os.path.join(self.tmp.name, "t.db")
        full = self.write("ru_full.po", ru_po(
            'msgstr[0] "%d файл"\n'
            'msgstr[1] "%d файла"\n'
            'msgstr[2] "%d файлов"\n'))

        self.import_po(full, db, "--lang", "ru")
        first = self.rows(db)
        r = self.import_po(full, db, "--lang", "ru")
        self.assertIn("entries written: 1", r.stdout)
        self.assertEqual(self.rows(db), first)

    def test_fuzzy_entry_removes_old_translation(self):
        db = os.path.join(self.tmp.name, "t.db")
        normal = self.write("normal.po", en_po(
            '#: a.cpp:10\nmsgid "Open"\nmsgstr "打开"\n'))
        fuzzy = self.write("fuzzy.po", en_po(
            '#: a.cpp:10\n#, fuzzy\nmsgid "Open"\nmsgstr "待复核"\n'))

        self.import_po(normal, db, "--lang", "en")
        self.assertEqual(self.rows(db), [("Open", 0, "打开")])

        r = self.import_po(fuzzy, db, "--lang", "en")
        self.assertIn("fuzzy skipped: 1", r.stdout)
        self.assertIn("entries removed: 1", r.stdout)
        self.assertEqual(self.rows(db), [])


if __name__ == "__main__":
    unittest.main()
