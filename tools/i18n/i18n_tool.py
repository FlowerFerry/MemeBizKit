#!/usr/bin/env python3
"""i18n translation tool: extract translatable strings from C++ sources,
export them as PO files, and import translated PO files into SQLite databases.

Usage:
    i18n_tool.py extract [--config CONFIG] [-o OUTPUT] [--sources DIR...] [--functions FUNC...]
    i18n_tool.py import --po FILE --db FILE [--lang CODE] [--prune]
    i18n_tool.py check --po FILE [--pot FILE]
    i18n_tool.py stats --db FILE [--lang CODE]
"""

import argparse
import copy
import fnmatch
import json
import os
import sys
from pathlib import Path
from datetime import datetime

# Add current directory to path for module imports
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from cpp_lexer import scan_file, ExtractStats
from po_file import PoEntry, read_po, write_po, get_header
from db_writer import write_entries, read_entries, normalize_lang, guess_plural_rule, plural_form_count


# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------

DEFAULT_CONFIG = {
    "source_lang": "en",
    "functions": ["tr", "tr_ctx", "tr_n", "tr_ctx_n"],
    "sources": ["."],
    "exclude": ["**/deps/**", "**/thirdparty/**", "**/*.moc", "**/build/**"],
    "extensions": [".h", ".hpp", ".hxx", ".c", ".cc", ".cpp", ".cxx", ".inl"],
    "po": {
        "project": "Project",
        "charset": "UTF-8",
        "translator_comments": "zh"
    },
    "db": {
        "path": "translations.db"
    }
}


def load_config(config_path):
    """Load configuration file and merge with defaults."""
    config = copy.deepcopy(DEFAULT_CONFIG)
    if config_path and os.path.exists(config_path):
        with open(config_path, "r", encoding="utf-8") as f:
            user_config = json.load(f)
            # Deep merge
            for key, value in user_config.items():
                if key in config and isinstance(config[key], dict) and isinstance(value, dict):
                    config[key].update(value)
                else:
                    config[key] = value
    return config


def _is_excluded(rel_path, patterns):
    """True when a relative path (file or directory) matches an exclude pattern.

    fnmatch alone cannot express "the first component may be the excluded one":
    the pattern "**/deps/**" becomes ".*/deps/.*", so a top level "deps" never
    matches. Here the leading "**/" and the trailing "/**" are dropped and every
    path component is tested, so a pattern also covers whole subtrees.
    """
    rel = os.path.normpath(rel_path).replace("\\", "/")
    if rel in ("", "."):
        return False

    parts = rel.split("/")
    for pattern in patterns:
        core = pattern.replace("\\", "/")
        if core.endswith("/**"):
            core = core[:-3]
        if core.startswith("**/"):
            core = core[3:]
        if not core:
            continue

        if "/" in core:
            # Multi component pattern: compare against the whole path.
            if rel == core or rel.startswith(core + "/") or fnmatch.fnmatch(rel, core):
                return True
        elif any(fnmatch.fnmatch(part, core) for part in parts):
            return True

    return False


# ---------------------------------------------------------------------------
# Translation key conflict detection (R27)
# ---------------------------------------------------------------------------
#
# The runtime catalog in db_writer.py is keyed by (lang, ctx, msgid): a
# plural entry (msgid_plural + msgstr[N]) and a singular entry with the same
# ctx and msgid are the SAME key, not two entries.  Extraction and PO
# processing therefore reject input where one (ctx, msgid) carries different
# plural definitions (singular vs plural, or two different msgid_plural
# strings) before any file or database is written.


def _format_key_conflict(ctx, msgid, variants):
    """variants: sorted list of (msgid_plural or None, [location strings])."""
    parts = []
    for plural, locs in variants:
        what = "singular" if plural is None else f'plural "{plural}"'
        where = ", ".join(sorted(set(locs))) if locs else "<unknown location>"
        parts.append(f"{what} at {where}")
    ctx_text = f' (ctx "{ctx}")' if ctx else ""
    return (f'Error: translation key conflict for msgid "{msgid}"{ctx_text}: '
            + "; ".join(parts)
            + ". The runtime catalog stores one entry per ctx + msgid; "
              "use a distinct msgctxt to keep different meanings apart.")


def find_key_conflicts(records):
    """Return formatted conflict errors when records share the runtime
    catalog key (ctx, msgid) but disagree on their plural definition.

    records: iterable of (ctx, msgid, msgid_plural, [location strings]).
    Output is order independent: groups, variants and locations are sorted,
    so swapping the input entry order yields identical diagnostics.
    """
    groups = {}
    for ctx, msgid, plural, locs in records:
        groups.setdefault((ctx, msgid), {}).setdefault(plural, []).extend(locs)
    errors = []
    for ctx, msgid in sorted(groups):
        variants = groups[(ctx, msgid)]
        if len(variants) <= 1:
            continue
        ordered = sorted(variants.items(),
                         key=lambda kv: (kv[0] is not None, kv[0] or ""))
        errors.append(_format_key_conflict(ctx, msgid, ordered))
    return errors


def _entry_text(value):
    if isinstance(value, bytes):
        return value.decode("utf-8", "replace")
    return value


def _extracted_records(entries):
    for e in entries.values():
        plural = None if e.msgid_plural is None else _entry_text(e.msgid_plural)
        yield (e.ctx, _entry_text(e.msgid), plural,
               [f"{path}:{line}" for path, line in e.refs])


def _po_entry_records(po_path, entries):
    for e in entries:
        if e.is_header:
            continue
        if e.locations:
            locs = [f"{path}:{line}" for path, line in e.locations]
        elif e.line:
            locs = [f"{po_path}:{e.line}"]
        else:
            locs = []
        yield (e.ctx, e.msgid, e.msgid_plural, locs)


def collect_files(config, base_dir="."):
    """Collect source files to scan."""

    sources = config.get("sources", ["."])
    exclude = config.get("exclude", [])
    extensions = set(config.get("extensions", [".h", ".hpp", ".c", ".cpp"]))

    files = []
    for src in sources:
        src_path = os.path.join(base_dir, src)
        if os.path.isfile(src_path):
            files.append(src_path)
        elif os.path.isdir(src_path):
            for root, dirs, filenames in os.walk(src_path):
                rel_root = os.path.relpath(root, base_dir)

                # Prune the excluded subtrees: skipping only the files of a
                # directory would still walk into its children.
                dirs[:] = [d for d in dirs
                           if not _is_excluded(os.path.join(rel_root, d), exclude)]

                for fname in filenames:
                    ext = os.path.splitext(fname)[1].lower()
                    if ext not in extensions:
                        continue
                    if _is_excluded(os.path.join(rel_root, fname), exclude):
                        continue
                    full_path = os.path.join(root, fname)
                    files.append(full_path)

    return files


# ---------------------------------------------------------------------------
# extract command
# ---------------------------------------------------------------------------

def cmd_extract(args):
    """Scan source files and generate .pot template."""
    config = load_config(args.config)

    # Command line arguments override config
    if args.sources:
        config["sources"] = args.sources
    if args.functions:
        config["functions"] = args.functions
    if args.output:
        output_path = args.output
    else:
        output_path = config.get("output", "messages.pot")

    base_dir = args.base_dir or "."
    files = collect_files(config, base_dir)

    if not files:
        print("Error: no files found to scan", file=sys.stderr)
        return 1

    print(f"Scanning {len(files)} file(s)...")

    entries = {}  # key -> Entry
    stats = ExtractStats()

    for fpath in files:
        relpath = os.path.relpath(fpath, base_dir).replace("\\", "/")
        funcs = set(config["functions"])
        scan_file(fpath, relpath, funcs, entries, stats)

    # R27: the runtime catalog keys entries by (ctx, msgid) only, so two
    # extraction keys that share ctx+msgid but disagree on the plural shape
    # (singular vs plural, or different msgid_plural) would overwrite each
    # other in the database.  Refuse to emit an ambiguous .pot instead.
    conflicts = find_key_conflicts(_extracted_records(entries))
    if conflicts:
        for message in conflicts:
            print(message, file=sys.stderr)
        return 1

    # Generate PO entries
    po_entries = []
    for entry in entries.values():
        ctx = entry.ctx
        msgid = entry.msgid.decode("utf-8") if isinstance(entry.msgid, bytes) else entry.msgid
        msgid_plural = entry.msgid_plural.decode("utf-8") if entry.msgid_plural and isinstance(entry.msgid_plural, bytes) else entry.msgid_plural

        msgstr_plural = {}
        if msgid_plural:
            # Plural forms: default 2 (English rule)
            msgstr_plural = {0: "", 1: ""}

        po_entries.append(PoEntry(
            ctx=ctx,
            msgid=msgid,
            msgid_plural=msgid_plural,
            msgstr_plural=msgstr_plural,
            locations=entry.refs
        ))

    # Write PO file
    project = config.get("po", {}).get("project", "Project")
    write_po(output_path, po_entries,
             source_lang=config["source_lang"],
             target_lang="",
             project=project)

    print(f"OK: extracted {len(po_entries)} translatable string(s)")
    print(f"  - files scanned: {stats.files_scanned}")
    print(f"  - files skipped: {stats.files_skipped}")
    print(f"  - calls found: {stats.calls}")
    if stats.dynamic:
        print(f"  - dynamic calls (not extracted): {len(stats.dynamic)}")
    print(f"  - output: {output_path}")

    return 0


# ---------------------------------------------------------------------------
# import command
# ---------------------------------------------------------------------------

def cmd_import(args):
    """Read PO file and write to SQLite database."""
    if not os.path.exists(args.po):
        print(f"Error: PO file not found: {args.po}", file=sys.stderr)
        return 1

    # Parse errors abort here, before write_entries() is ever called, so a
    # malformed PO never modifies the existing database (even with --prune).
    try:
        po_entries = read_po(args.po)
    except ValueError as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    if not po_entries:
        print("Error: PO file is empty", file=sys.stderr)
        return 1

    # R27: the database is keyed by (lang, ctx, msgid) -- msgid_plural is not
    # part of the key.  Two entries sharing ctx+msgid but defining different
    # plural shapes would make the result depend on entry order, so reject
    # them before touching the database.
    conflicts = find_key_conflicts(_po_entry_records(args.po, po_entries))
    if conflicts:
        for message in conflicts:
            print(message, file=sys.stderr)
        return 1

    # Get language from PO header
    header = get_header(po_entries)
    lang = args.lang or header.get("Language", "")
    if not lang:
        print("Error: cannot determine target language (PO file missing Language field, or use --lang)", file=sys.stderr)
        return 1

    lang = normalize_lang(lang)

    # Get plural rule from PO header
    plural_rule = header.get("Plural-Forms", "")
    if not plural_rule:
        plural_rule = guess_plural_rule(lang)
    nplurals = plural_form_count(plural_rule, lang)

    # Convert PO entries to database format
    db_entries = []
    fuzzy_skipped = 0
    for e in po_entries:
        if e.is_header:
            continue
        if not e.msgid:
            continue

        # Fuzzy entries are unreviewed: keep them out of the runtime catalog
        # and remove any previous translation stored under the same key.
        if "fuzzy" in e.flags:
            fuzzy_skipped += 1
            db_entries.append((e.ctx, e.msgid, {}))
            continue

        if e.is_plural:
            forms = {i: e.msgstr_plural.get(i, "") for i in range(nplurals)}
            if not all(forms.values()):
                # A partial plural is not a usable translation.
                forms = {}
        else:
            forms = {0: e.msgstr} if e.msgstr else {}

        db_entries.append((e.ctx, e.msgid, forms))

    # Write to database
    db_path = args.db
    written, skipped, removed, pruned = write_entries(
        db_path, lang, db_entries, plural_rule,
        verbose=args.verbose, prune=args.prune)

    print(f"OK: imported {lang}")
    print(f"  - entries written: {written}")
    print(f"  - entries skipped: {skipped}")
    if removed:
        print(f"  - entries removed: {removed}")
    if fuzzy_skipped:
        print(f"  - fuzzy skipped: {fuzzy_skipped}")
    if pruned:
        print(f"  - rows pruned: {pruned}")
    print(f"  - database: {db_path}")

    return 0


# ---------------------------------------------------------------------------
# check command
# ---------------------------------------------------------------------------

def cmd_check(args):
    """Check translation completeness of PO file."""
    if not os.path.exists(args.po):
        print(f"Error: PO file not found: {args.po}", file=sys.stderr)
        return 1

    # Parse errors abort here, before write_entries() is ever called, so a
    # malformed PO never modifies the existing database (even with --prune).
    try:
        po_entries = read_po(args.po)
    except ValueError as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    if not po_entries:
        print("Error: PO file is empty", file=sys.stderr)
        return 1

    # R27: same runtime-key rule as import -- report conflicting singular /
    # plural definitions for one ctx+msgid with the same diagnostics no
    # matter which entry comes first in the PO file.
    conflicts = find_key_conflicts(_po_entry_records(args.po, po_entries))
    if conflicts:
        for message in conflicts:
            print(message, file=sys.stderr)
        return 1

    header = get_header(po_entries)
    # R29: normalize before plural-rule inference so zh_CN / zh-CN map to the
    # same language (and the printed name matches import/stats).
    lang = normalize_lang(header.get("Language", "unknown"))
    plural_rule = header.get("Plural-Forms", "") or guess_plural_rule(lang)
    nplurals = plural_form_count(plural_rule, lang)

    total = 0
    translated = 0
    untranslated = 0
    fuzzy = 0

    for e in po_entries:
        if e.is_header:
            continue
        total += 1

        is_fuzzy = "fuzzy" in e.flags
        if e.is_plural:
            # Every form the language needs must have a value; omitted form
            # lines count as missing, not merely "not present in the file".
            complete = all(e.msgstr_plural.get(i) for i in range(nplurals))
            if complete and is_fuzzy:
                fuzzy += 1
            elif complete:
                translated += 1
            else:
                untranslated += 1
        else:
            if e.msgstr and is_fuzzy:
                fuzzy += 1
            elif e.msgstr:
                translated += 1
            else:
                untranslated += 1

    print(f"Translation check: {lang}")
    print(f"  - total entries: {total}")
    print(f"  - translated: {translated}")
    print(f"  - untranslated: {untranslated}")
    if fuzzy:
        print(f"  - fuzzy: {fuzzy}")

    if untranslated > 0:
        print(f"\nWarning: {untranslated} untranslated entry(ies)")
    if fuzzy:
        print(f"Warning: {fuzzy} fuzzy entry(ies) need review")
    if untranslated > 0 or fuzzy > 0:
        return 1

    print("\nOK: translation is complete")
    return 0


# ---------------------------------------------------------------------------
# stats command
# ---------------------------------------------------------------------------

def cmd_stats(args):
    """Display database statistics."""
    if not os.path.exists(args.db):
        print(f"Error: database not found: {args.db}", file=sys.stderr)
        return 1

    import sqlite3
    conn = sqlite3.connect(args.db)

    # Query language list
    langs = conn.execute("SELECT lang FROM i18n_language ORDER BY lang").fetchall()

    if not langs:
        print("Database is empty")
        conn.close()
        return 0

    print(f"Database: {args.db}")
    print(f"Languages: {len(langs)}\n")

    # R29: normalize the filter (and the stored code) so --lang zh_CN matches
    # the normalized zh-CN rows written by import.
    lang_filter = normalize_lang(args.lang) if args.lang else ""
    for (lang,) in langs:
        if lang_filter and normalize_lang(lang) != lang_filter:
            continue

        # Query entry count for this language
        count = conn.execute(
            "SELECT COUNT(*) FROM (SELECT DISTINCT ctx, msgid FROM i18n_message WHERE lang = ?)",
            (lang,)
        ).fetchone()[0]

        # Query plural rule
        rule = conn.execute(
            "SELECT plural_rule FROM i18n_language WHERE lang = ?",
            (lang,)
        ).fetchone()
        rule = rule[0] if rule else ""

        print(f"  {lang}: {count} translation(s)")
        if rule:
            print(f"    plural rule: {rule[:60]}...")

    conn.close()
    return 0


# ---------------------------------------------------------------------------
# Main program
# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(
        description="i18n translation tool: extract translatable strings from C++ sources, export as PO files, import into SQLite databases"
    )
    subparsers = parser.add_subparsers(dest="command", help="sub-command")

    # extract
    p_extract = subparsers.add_parser("extract", help="scan source files and generate .pot template")
    p_extract.add_argument("--config", help="configuration file path (JSON)")
    p_extract.add_argument("-o", "--output", help="output file path (default: messages.pot)")
    p_extract.add_argument("--sources", nargs="+", help="source file directories (override config)")
    p_extract.add_argument("--functions", nargs="+", help="translation function names (override config)")
    p_extract.add_argument("--base-dir", help="base directory (for computing relative paths)")

    # import
    p_import = subparsers.add_parser("import", help="read PO file and write to SQLite database")
    p_import.add_argument("--po", required=True, help="PO file path")
    p_import.add_argument("--db", required=True, help="database path")
    p_import.add_argument("--lang", help="target language (override Language field in PO file)")
    p_import.add_argument("--prune", action="store_true",
                          help="delete translations for entries absent from the PO")
    p_import.add_argument("-v", "--verbose", action="store_true", help="verbose output")

    # check
    p_check = subparsers.add_parser("check", help="check translation completeness of PO file")
    p_check.add_argument("--po", required=True, help="PO file path")

    # stats
    p_stats = subparsers.add_parser("stats", help="display database statistics")
    p_stats.add_argument("--db", required=True, help="database path")
    p_stats.add_argument("--lang", help="show statistics for specified language only")

    args = parser.parse_args()

    if not args.command:
        parser.print_help()
        return 1

    if args.command == "extract":
        return cmd_extract(args)
    elif args.command == "import":
        return cmd_import(args)
    elif args.command == "check":
        return cmd_check(args)
    elif args.command == "stats":
        return cmd_stats(args)
    else:
        parser.print_help()
        return 1


if __name__ == "__main__":
    sys.exit(main())
