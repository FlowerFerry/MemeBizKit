"""Regression tests for load_config: loading a file must not mutate the module
level defaults, and two calls must not share state.

Run from the repository root:

    python -m unittest discover -s tools/i18n/tests -v
"""

import copy
import json
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
I18N = os.path.dirname(HERE)
sys.path.insert(0, I18N)

import i18n_tool


class LoadConfigTest(unittest.TestCase):
    def setUp(self):
        # Keep the tests independent: a polluting load_config would otherwise
        # leak into every test that runs after it.
        self._saved_defaults = copy.deepcopy(i18n_tool.DEFAULT_CONFIG)

    def tearDown(self):
        i18n_tool.DEFAULT_CONFIG.clear()
        i18n_tool.DEFAULT_CONFIG.update(self._saved_defaults)

    def _write_config(self, data):
        fd, path = tempfile.mkstemp(suffix=".json")
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(data, f)
        self.addCleanup(os.remove, path)
        return path

    def test_nested_override_does_not_touch_defaults(self):
        path = self._write_config({
            "po": {"project": "X"},
            "db": {"path": "/custom/x.db"},
        })

        config = i18n_tool.load_config(path)

        # the user values are applied ...
        self.assertEqual(config["po"]["project"], "X")
        self.assertEqual(config["db"]["path"], "/custom/x.db")
        # ... and the defaults are untouched
        self.assertEqual(i18n_tool.DEFAULT_CONFIG["po"]["project"], "Project")
        self.assertEqual(i18n_tool.DEFAULT_CONFIG["db"]["path"], "translations.db")
        # values the file does not mention keep their default
        self.assertEqual(config["po"]["charset"], "UTF-8")

    def test_second_load_returns_pristine_defaults(self):
        path = self._write_config({"po": {"project": "X"}})
        i18n_tool.load_config(path)

        pristine = i18n_tool.load_config(None)

        self.assertEqual(pristine["po"]["project"], "Project")
        self.assertEqual(pristine["db"]["path"], "translations.db")
        self.assertIsNot(pristine["po"], i18n_tool.DEFAULT_CONFIG["po"])

    def test_returned_configs_are_independent(self):
        first = i18n_tool.load_config(None)
        second = i18n_tool.load_config(None)

        self.assertIsNot(first["po"], second["po"])
        self.assertIsNot(first["functions"], second["functions"])

        first["po"]["charset"] = "GBK"
        first["functions"].append("tr_extra")

        self.assertEqual(second["po"]["charset"], "UTF-8")
        self.assertNotIn("tr_extra", second["functions"])
        self.assertEqual(i18n_tool.DEFAULT_CONFIG["po"]["charset"], "UTF-8")
        self.assertNotIn("tr_extra", i18n_tool.DEFAULT_CONFIG["functions"])


if __name__ == "__main__":
    unittest.main()
