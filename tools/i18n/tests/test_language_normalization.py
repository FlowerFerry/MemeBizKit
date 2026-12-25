"""Regression tests for R29: language code normalization across check,
import and stats.

The same language may be written as zh_CN, zh-CN, pt_BR, pt-BR, ru_RU, ...
Every command must normalize it with normalize_lang() before language-based
inference, plural-rule selection or filtering, so completeness checks, stored
catalog data and stats agree with each other.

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

from db_writer import BUILTIN_RULES


def plural_entry(forms):
    lines = [
        '#: a.cpp:1',
        'msgid "%d file"',
        'msgid_plural "%d files"',
    ]
    for idx, text in enumerate(forms):
        lines.append(f'msgstr[{idx}] "{text}"')
    return "\n".join(lines) + "\n"


def make_po(language, forms):
    return ('msgid ""\n'
            'msgstr ""\n'
            f'"Language: {language}\\n"\n'
            '"Content-Type: text/plain; charset=UTF-8\\n"\n'
            '\n' + plural_entry(forms))


class LanguageNormalizationTests(unittest.TestCase):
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

    def db_languages(self, db):
        conn = sqlite3.connect(db)
        try:
            return conn.execute(
                "SELECT lang, plural_rule FROM i18n_language ORDER BY lang"
            ).fetchall()
        finally:
            conn.close()

    # ------------------------------------------------------------------
    # check: plural-form count must follow the normalized language
    # ------------------------------------------------------------------

    def test_check_zh_cn_with_one_plural_form_is_complete(self):
        po = self.write("zh_cn.po", make_po("zh_CN", ["文件"]))
        r = self.run_tool("check", "--po", po)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("Translation check: zh-CN", r.stdout)
        self.assertIn("total entries: 1", r.stdout)
        self.assertIn("translated: 1", r.stdout)
        self.assertIn("untranslated: 0", r.stdout)

    def test_check_ru_ru_with_two_forms_is_incomplete(self):
        # ru needs three plural forms; without normalization the language
        # would fall back to the two-form English rule and look complete.
        po = self.write("ru_ru_2.po", make_po("ru_RU", ["файл", "файла"]))
        r = self.run_tool("check", "--po", po)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("Translation check: ru-RU", r.stdout)
        self.assertIn("untranslated: 1", r.stdout)

    def test_check_reports_normalized_language(self):
        cases = [
            ("zh-CN", "zh-CN", ["文件"]),
            ("zh_CN", "zh-CN", ["文件"]),
            ("pt_BR", "pt-BR", ["arquivo", "arquivos"]),
            ("pt-BR", "pt-BR", ["arquivo", "arquivos"]),
            ("ru_RU", "ru-RU", ["файл", "файла", "файлов"]),
            ("ru-RU", "ru-RU", ["файл", "файла", "файлов"]),
        ]
        for raw, normalized, forms in cases:
            with self.subTest(language=raw):
                po = self.write(f"check_{raw}.po", make_po(raw, forms))
                r = self.run_tool("check", "--po", po)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertIn(f"Translation check: {normalized}", r.stdout)
                self.assertIn("translated: 1", r.stdout)
                self.assertIn("untranslated: 0", r.stdout)

    # ------------------------------------------------------------------
    # import: storage and plural rule follow the normalized language
    # ------------------------------------------------------------------

    def test_import_stores_normalized_language_and_rule(self):
        cases = [
            ("zh_CN", "zh-CN", ["文件"], BUILTIN_RULES["one"]),
            ("pt_BR", "pt-BR", ["arquivo", "arquivos"], BUILTIN_RULES["fr"]),
            ("ru_RU", "ru-RU",
             ["файл", "файла", "файлов"], BUILTIN_RULES["ru"]),
        ]
        for raw, normalized, forms, rule in cases:
            with self.subTest(language=raw):
                po = self.write(f"import_{raw}.po", make_po(raw, forms))
                db = os.path.join(self.tmp.name, f"import_{raw}.db")
                r = self.run_tool("import", "--po", po, "--db", db)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertIn(f"OK: imported {normalized}", r.stdout)
                self.assertEqual(self.db_languages(db),
                                 [(normalized, rule)])

    # ------------------------------------------------------------------
    # stats: --lang filter uses the normalized language
    # ------------------------------------------------------------------

    def test_stats_lang_filter_accepts_underscore_and_hyphen(self):
        db = os.path.join(self.tmp.name, "stats.db")
        seed = [
            ("z.po", make_po("zh_CN", ["文件"])),
            ("p.po", make_po("pt_BR", ["arquivo", "arquivos"])),
            ("r.po", make_po("ru_RU", ["файл", "файла", "файлов"])),
        ]
        for name, text in seed:
            po = self.write(name, text)
            r = self.run_tool("import", "--po", po, "--db", db)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

        for raw, normalized in (("zh_CN", "zh-CN"),
                                ("pt_BR", "pt-BR"),
                                ("ru_RU", "ru-RU")):
            with self.subTest(language=raw):
                raw_run = self.run_tool("stats", "--db", db, "--lang", raw)
                norm_run = self.run_tool("stats", "--db", db, "--lang", normalized)
                for r in (raw_run, norm_run):
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                    self.assertIn(f"  {normalized}: 1 translation(s)",
                                  r.stdout)
                self.assertEqual(raw_run.stdout, norm_run.stdout)
                self.assertEqual(raw_run.stderr, norm_run.stderr)

    # ------------------------------------------------------------------
    # The three commands agree for every spelling of the same language
    # ------------------------------------------------------------------

    def test_check_import_and_stats_agree_across_spellings(self):
        cases = [
            ("zh_CN", "zh-CN", ["文件"], "one"),
            ("zh-CN", "zh-CN", ["文件"], "one"),
            ("pt_BR", "pt-BR", ["arquivo", "arquivos"], "fr"),
            ("ru_RU", "ru-RU", ["файл", "файла", "файлов"], "ru"),
        ]
        for raw, normalized, forms, rule_name in cases:
            with self.subTest(language=raw):
                po = self.write(f"agree_{raw}.po", make_po(raw, forms))
                db = os.path.join(self.tmp.name, f"agree_{raw}.db")

                check = self.run_tool("check", "--po", po)
                self.assertEqual(check.returncode, 0,
                                 check.stdout + check.stderr)
                self.assertIn(f"Translation check: {normalized}",
                              check.stdout)
                self.assertIn("translated: 1", check.stdout)

                imp = self.run_tool("import", "--po", po, "--db", db)
                self.assertEqual(imp.returncode, 0, imp.stdout + imp.stderr)
                self.assertIn(f"OK: imported {normalized}", imp.stdout)
                self.assertEqual(
                    self.db_languages(db),
                    [(normalized, BUILTIN_RULES[rule_name])])

                stats = self.run_tool("stats", "--db", db, "--lang", raw)
                self.assertEqual(stats.returncode, 0,
                                 stats.stdout + stats.stderr)
                self.assertIn(f"  {normalized}: 1 translation(s)",
                              stats.stdout)


if __name__ == "__main__":
    unittest.main()
