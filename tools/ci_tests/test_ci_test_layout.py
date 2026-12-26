"""Regression tests for R32: CI test discovery and repository test layout.

The tests inspect the CMake test graph reachable from unit_test/CMakeLists.txt
without configuring or building the project. They check that tracked test
projects are registered with CTest, that the SQLite lifecycle tests have an
isolated CTest entry, that key public headers are covered by multi-translation
unit link tests, and that CI enforces a non-empty discovery result.

Run from the repository root:

    python -m unittest discover -s tools/ci_tests -v
"""

import os
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
UNIT_TEST_ROOT = ROOT / "unit_test"
ROOT_CMAKE = UNIT_TEST_ROOT / "CMakeLists.txt"
CI_WORKFLOW = ROOT / ".github" / "workflows" / "ci.yml"

CONTAINER_TESTS = ("test_mkhmap", "test_nested_hmap")
REQUIRED_TEST_NAMES = (
    "unit_test",
    "test_i18n_no_sqlite",
    "test_lmdb_id_mapper_read_lifetime",
    "test_sqlite3_sequence_lifecycle",
    "test_mkhmap",
    "test_nested_hmap",
)

# Public headers whose inline/out-of-class definitions must be link-safe when
# included from multiple translation units of the same executable.
LINKAGE_HEADERS = (
    "mmbkpp/container/mkhmap.hpp",
    "mmbkpp/container/nested_hmap.hpp",
    "mmbkpp/container/dkhmap.hpp",
    "mmbkpp/strg/sqlite3_sequence.hpp",
    "mmbkpp/app/lmdb_group.hpp",
    "mmbkpp/wrap/paho_mqtt/async_client.hpp",
)


def _strip_cmake_comments(text):
    """Drop CMake # comments outside double-quoted strings."""
    result = []
    for line in text.splitlines():
        in_quote = False
        kept = []
        escaped = False
        for ch in line:
            if ch == '"' and not escaped:
                in_quote = not in_quote
            if ch == "#" and not in_quote:
                break
            kept.append(ch)
            escaped = (ch == "\\" and not escaped)
            if ch != "\\":
                escaped = False
        result.append("".join(kept))
    return "\n".join(result)


def _call_bodies(text, command):
    """Yield the argument text of every command(...) call in a CMake file."""
    pattern = re.compile(
        r"(?<![A-Za-z0-9_])" + re.escape(command) + r"\s*\(", re.IGNORECASE
    )
    for match in pattern.finditer(text):
        start = match.end()
        depth = 1
        in_quote = False
        escaped = False
        i = start
        while i < len(text):
            ch = text[i]
            if ch == '"' and not escaped:
                in_quote = not in_quote
            elif not in_quote:
                if ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
                    if depth == 0:
                        yield text[start:i]
                        break
            escaped = (ch == "\\" and not escaped)
            if ch != "\\":
                escaped = False
            i += 1


def _split_args(text):
    """Split CMake command arguments on whitespace, removing double quotes."""
    args = []
    i = 0
    n = len(text)
    while i < n:
        while i < n and text[i].isspace():
            i += 1
        if i >= n:
            break
        if text[i] == '"':
            i += 1
            out = []
            escaped = False
            while i < n:
                ch = text[i]
                if ch == '"' and not escaped:
                    i += 1
                    break
                if ch == "\\" and not escaped:
                    escaped = True
                    out.append(ch)
                    i += 1
                    continue
                out.append(ch)
                escaped = False
                i += 1
            args.append("".join(out))
            continue
        start = i
        while i < n and not text[i].isspace():
            i += 1
        args.append(text[start:i])
    return args


def _expand_vars(text, variables):
    for _ in range(5):
        changed = False
        for name, values in variables.items():
            token = "${" + name + "}"
            if token in text:
                replacement = " ".join(values) if isinstance(values, list) else values
                text = text.replace(token, replacement)
                changed = True
        if not changed:
            break
    return text


def _parse_cmake_file(path):
    raw = path.read_text(encoding="utf-8-sig", errors="replace")
    text = _strip_cmake_comments(raw)

    variables = {
        "CMAKE_CURRENT_SOURCE_DIR": [str(path.parent)],
        "CMAKE_CURRENT_LIST_DIR": [str(path.parent)],
        "CMAKE_SOURCE_DIR": [str(UNIT_TEST_ROOT)],
        "CMAKE_CURRENT_SOURCE_DIR": [str(path.parent)],
    }

    for body in _call_bodies(text, "project"):
        args = _split_args(body)
        if args:
            variables["PROJECT_NAME"] = [args[0]]
            variables["PROJECT_SOURCE_DIR"] = [str(path.parent)]
        break

    for body in _call_bodies(text, "set"):
        args = _split_args(_expand_vars(body, variables))
        if len(args) >= 2:
            values = []
            for arg in args[1:]:
                values.extend(part for part in arg.split(";") if part)
            variables[args[0]] = values

    expanded = _expand_vars(text, variables)

    subdirs = []
    for body in _call_bodies(expanded, "add_subdirectory"):
        args = _split_args(body)
        if args:
            subdirs.append(args[0])

    tests = []
    for body in _call_bodies(expanded, "add_test"):
        args = _split_args(body)
        if not args:
            continue
        if args[0].upper() == "NAME":
            if len(args) >= 2:
                tests.append(args[1])
        else:
            tests.append(args[0])

    targets = {}
    for body in _call_bodies(expanded, "add_executable"):
        args = _split_args(body)
        if not args:
            continue
        target = args[0]
        sources = targets.setdefault(target, set())
        for arg in args[1:]:
            if arg.upper() in ("WIN32", "MACOSX_BUNDLE", "EXCLUDE_FROM_ALL"):
                continue
            if re.search(r"\.(cpp|cc|cxx|c)$", arg, re.IGNORECASE):
                source = Path(arg)
                if not source.is_absolute():
                    source = path.parent / source
                sources.add(source.resolve())

    for body in _call_bodies(expanded, "target_sources"):
        args = _split_args(body)
        if len(args) < 2:
            continue
        target = args[0]
        sources = targets.setdefault(target, set())
        for arg in args[1:]:
            if arg.upper() in ("PRIVATE", "PUBLIC", "INTERFACE"):
                continue
            if re.search(r"\.(cpp|cc|cxx|c)$", arg, re.IGNORECASE):
                source = Path(arg)
                if not source.is_absolute():
                    source = path.parent / source
                sources.add(source.resolve())

    return {
        "path": path,
        "subdirs": subdirs,
        "tests": tests,
        "targets": targets,
    }


def _collect_cmake_graph():
    units = {}
    queue = [ROOT_CMAKE.resolve()]
    repo_root = ROOT.resolve()
    while queue:
        path = queue.pop(0)
        if path in units or not path.is_file():
            continue
        try:
            rel_parts = path.relative_to(repo_root).parts
        except ValueError:
            continue
        if "deps" in rel_parts or "build" in rel_parts:
            continue
        unit = _parse_cmake_file(path)
        units[path] = unit
        for subdir in unit["subdirs"]:
            candidate = Path(subdir)
            if not candidate.is_absolute():
                candidate = path.parent / candidate
            candidate = candidate.resolve()
            cmake_file = candidate / "CMakeLists.txt" if candidate.is_dir() else candidate
            if cmake_file.is_file() and cmake_file not in units:
                queue.append(cmake_file)
    return units


def _all_tests(units):
    names = []
    for unit in units.values():
        names.extend(unit["tests"])
    return names


def _all_target_sources(units):
    targets = {}
    for unit in units.values():
        for name, sources in unit["targets"].items():
            targets.setdefault(name, set()).update(sources)
    return targets


def _source_includes(source_path, header):
    try:
        text = source_path.read_text(encoding="utf-8-sig", errors="replace")
    except OSError:
        return False
    pattern = re.compile(
        r'^\s*#\s*include\s*[<"]' + re.escape(header) + r'[>"]',
        re.MULTILINE,
    )
    return bool(pattern.search(text))


def _workflow_and_referenced_scripts():
    texts = []
    if CI_WORKFLOW.is_file():
        ci_text = CI_WORKFLOW.read_text(encoding="utf-8", errors="replace")
        texts.append((str(CI_WORKFLOW.relative_to(ROOT)), ci_text))
        for ref in re.findall(r"[A-Za-z0-9_./\\-]+\.(?:py|cmake|sh|ps1)", ci_text):
            candidate = ROOT / ref.replace("\\", "/")
            if candidate.is_file():
                try:
                    texts.append((ref, candidate.read_text(encoding="utf-8", errors="replace")))
                except OSError:
                    pass
    return texts


class CiTestLayoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.units = _collect_cmake_graph()
        cls.graph_paths = set(cls.units.keys())
        cls.test_names = _all_tests(cls.units)
        cls.targets = _all_target_sources(cls.units)

    def test_container_test_projects_are_reachable_from_root_cmake(self):
        reachable = {path.resolve() for path in self.graph_paths}
        for name in CONTAINER_TESTS:
            cmake_file = (UNIT_TEST_ROOT / name / "CMakeLists.txt").resolve()
            with self.subTest(project=name):
                self.assertIn(
                    cmake_file,
                    reachable,
                    f"{name} is tracked but not reachable from unit_test/CMakeLists.txt",
                )

    def test_container_tests_are_registered_with_ctest(self):
        for name in CONTAINER_TESTS:
            with self.subTest(test=name):
                self.assertIn(
                    name,
                    self.test_names,
                    f"{name} has no add_test() registration",
                )

    def test_sqlite3_sequence_lifecycle_has_isolated_ctest_test(self):
        lifecycle_names = [
            name
            for name in self.test_names
            if name != "unit_test"
            and "sqlite" in name.lower()
            and ("sequence" in name.lower() or "lifecycle" in name.lower())
        ]
        self.assertTrue(
            lifecycle_names,
            "tracked sqlite3_sequence lifecycle tests have no isolated CTest entry "
            f"(discovered: {sorted(self.test_names)})",
        )

    def test_all_required_suites_are_registered(self):
        for name in REQUIRED_TEST_NAMES:
            with self.subTest(test=name):
                self.assertIn(name, self.test_names)

    def test_tracked_test_sources_are_built_by_registered_suites(self):
        if not (ROOT / ".git").exists():
            self.skipTest("git metadata is unavailable")
        # Count checked-in tests only, so local experiments need no CMake entry.
        paths = subprocess.check_output(
            ["git", "ls-files", "--", "unit_test/unit_test/test_*.cpp"],
            cwd=ROOT, text=True,
        )
        registered = {
            source
            for name in self.test_names
            for source in self.targets.get(name, ())
        }
        missing = [p for p in paths.splitlines() if (ROOT / p).resolve() not in registered]
        self.assertFalse(missing, f"test sources absent from CTest targets: {missing}")

    def test_public_headers_have_multi_tu_link_coverage(self):
        missing = []
        for header in LINKAGE_HEADERS:
            covered = False
            for snippet_names, sources in self.targets.items():
                including = [src for src in sources if _source_includes(src, header)]
                if len(including) >= 2:
                    covered = True
                    break
            if not covered:
                missing.append(header)
        self.assertFalse(
            missing,
            "no CMake target links at least two translation units including: "
            + ", ".join(missing),
        )

    def test_ci_checks_non_empty_test_discovery(self):
        candidates = _workflow_and_referenced_scripts()
        self.assertTrue(candidates, "CI workflow not found")
        guard = None
        failure_markers = re.compile(
            r"Total Tests|assert|FATAL_ERROR|sys\.exit|exit\s+[1-9]|raise\s|"
            r"len\s*\(|>\s*=\s*|GREATER_EQUAL|LESS\s*|-\w*(?:lt|ge|le|gt)\b",
            re.IGNORECASE,
        )
        for name, text in candidates:
            if re.search(r"ctest\b[^\n]*(?:-N\b|--show-only)", text) and failure_markers.search(text):
                guard = name
                break
        self.assertIsNotNone(
            guard,
            "CI workflow does not check the discovered CTest count with "
            "ctest -N/--show-only and a failing count assertion",
        )

    def test_ci_still_runs_ctest_for_native_jobs(self):
        ci_text = CI_WORKFLOW.read_text(encoding="utf-8", errors="replace")
        self.assertIn("ctest --test-dir build", ci_text)

    def test_reachable_cmake_files_are_tracked(self):
        if not (ROOT / ".git").exists():
            self.skipTest("git metadata is unavailable")
        untracked = []
        for path in self.graph_paths:
            rel = path.relative_to(ROOT).as_posix()
            result = subprocess.run(
                ["git", "ls-files", "--error-unmatch", "--", rel],
                cwd=str(ROOT),
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            if result.returncode != 0:
                untracked.append(rel)
        self.assertEqual(
            untracked,
            [],
            "reachable CMake files must be tracked for a clean clone to build",
        )


if __name__ == "__main__":
    unittest.main()
