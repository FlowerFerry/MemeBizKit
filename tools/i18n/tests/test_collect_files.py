"""Regression tests for collect_files: the default exclude rules have to work.

Run from the repository root:

    python -m unittest discover -s tools/i18n/tests -v
"""

import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
I18N = os.path.dirname(HERE)
sys.path.insert(0, I18N)

import i18n_tool


class CollectFilesTest(unittest.TestCase):
    def setUp(self):
        self._dir = tempfile.mkdtemp(prefix="i18n_collect_")
        self.addCleanup(shutil.rmtree, self._dir, True)

    def _touch(self, rel):
        path = os.path.join(self._dir, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write('// tr("x")\n')
        return path

    def _collect(self, **overrides):
        config = dict(i18n_tool.DEFAULT_CONFIG)
        config.update(overrides)
        return sorted(os.path.relpath(p, self._dir).replace("\\", "/")
                      for p in i18n_tool.collect_files(config, self._dir))

    def test_top_level_deps_is_excluded(self):
        self._touch("src/x.cpp")
        self._touch("deps/y.cpp")

        self.assertEqual(self._collect(), ["src/x.cpp"])

    def test_children_of_an_excluded_directory_are_excluded(self):
        self._touch("src/x.cpp")
        self._touch("deps/y.cpp")
        self._touch("deps/sub/deep/z.cpp")

        self.assertEqual(self._collect(), ["src/x.cpp"])

    def test_nested_thirdparty_is_excluded(self):
        self._touch("src/x.cpp")
        self._touch("src/deep/thirdparty/q.cpp")

        self.assertEqual(self._collect(), ["src/x.cpp"])

    def test_build_prefix_is_not_over_excluded(self):
        self._touch("src/x.cpp")
        self._touch("build/b.cpp")
        self._touch("buildtools/t.cpp")

        self.assertEqual(self._collect(), ["buildtools/t.cpp", "src/x.cpp"])

    def test_file_level_pattern_is_honoured(self):
        self._touch("src/x.cpp")
        self._touch("src/gen/m.moc")

        extensions = list(i18n_tool.DEFAULT_CONFIG["extensions"]) + [".moc"]

        self.assertEqual(self._collect(extensions=extensions), ["src/x.cpp"])


if __name__ == "__main__":
    unittest.main()
