"""Reading and writing GNU gettext PO files.

PO layout:
  - header: the msgid "" entry carries the metadata (Language, Plural-Forms, ...)
  - entry:  [msgctxt] msgid [msgid_plural] msgstr [msgstr[N]]
  - comment: #. translator comment, #: location, #, flag
  - string:  written as "..." with escapes (\\n, \\t, \\", ...)
"""

import re
from datetime import datetime


class PoEntry:
    """One PO entry."""
    __slots__ = ("ctx", "msgid", "msgid_plural", "msgstr", "msgstr_plural",
                 "comment", "locations", "flags", "line")

    def __init__(self, ctx="", msgid="", msgid_plural=None, msgstr="",
                 msgstr_plural=None, comment="", locations=None, flags=None,
                 line=0):
        self.ctx = ctx
        self.msgid = msgid
        self.msgid_plural = msgid_plural
        self.msgstr = msgstr
        self.msgstr_plural = msgstr_plural or {}  # {0: "...", 1: "..."}
        self.comment = comment
        self.locations = locations or []  # [(file, line)]
        self.flags = list(flags or [])  # e.g. ["fuzzy", "c-format"]
        self.line = line  # 1-based line of the entry in the PO file, 0 if unknown

    @property
    def is_plural(self):
        return self.msgid_plural is not None

    @property
    def is_header(self):
        return self.msgid == "" and self.msgstr != ""


def _escape(s):
    """Escape a string for PO output."""
    s = s.replace("\\", "\\\\")
    s = s.replace('"', '\\"')
    s = s.replace("\n", "\\n")
    s = s.replace("\t", "\\t")
    return s


def _unescape(s):
    """Undo the escaping of a PO string (single pass)."""
    out = []
    i = 0
    n = len(s)
    while i < n:
        ch = s[i]
        if ch == "\\" and i + 1 < n:
            nxt = s[i + 1]
            if nxt == "\\":
                out.append("\\")
                i += 2
                continue
            if nxt == "n":
                out.append("\n")
                i += 2
                continue
            if nxt == "t":
                out.append("\t")
                i += 2
                continue
            if nxt == '"':
                out.append('"')
                i += 2
                continue
        out.append(ch)
        i += 1
    return "".join(out)


def _format_string(s, indent=0):
    """Format a string the way PO wraps long values."""
    if not s:
        return '""'
    escaped = _escape(s)
    # Short strings stay on one line.
    if len(escaped) < 70 and "\n" not in escaped:
        return f'"{escaped}"'
    # Long strings are split across lines.
    lines = []
    for line in escaped.split("\\n"):
        if line:
            lines.append(f'{" " * indent}"{line}\\n"')
    if not lines:
        return '""'
    # The first line carries no trailing newline.
    lines[0] = lines[0].replace("\\n", "")
    return "\n".join(lines)


_FIELD_RE = re.compile(r"^(msgctxt|msgid_plural|msgid|msgstr)(?:\s+(.*))?$")
_MSGSTR_FORM_RE = re.compile(r"^msgstr\[(\d+)\]\s+(.*)$")


def _parse_quoted(text, lineno):
    """Parse one PO double-quoted string and return its unescaped value.

    ``text`` is the remainder of a line (the keyword has been removed).
    Missing quotes, an unterminated string and trailing text after the
    closing quote are reported as errors carrying the 1-based line number.
    """
    text = text.strip()
    if not text.startswith('"'):
        raise ValueError(
            f"PO parse error at line {lineno}: expected a double-quoted string")
    out = []
    i = 1
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "\\":
            if i + 1 >= n:
                raise ValueError(
                    f"PO parse error at line {lineno}: unterminated escape sequence")
            out.append(ch)
            out.append(text[i + 1])
            i += 2
            continue
        if ch == '"':
            if text[i + 1:].strip():
                raise ValueError(
                    f"PO parse error at line {lineno}: "
                    "unexpected text after the closing quote")
            return _unescape("".join(out))
        out.append(ch)
        i += 1
    raise ValueError(f"PO parse error at line {lineno}: unterminated string")


class _PoParser:
    """Line-oriented PO parser with explicit entry boundaries.

    An entry ends at a blank line, at EOF, or right before a new msgctxt /
    msgid / comment block once its msgstr (or msgstr[N] forms) is present.
    Duplicate fields and lines that cannot be classified raise ValueError
    with the 1-based source line number.
    """

    def __init__(self, lines):
        self.lines = lines
        self.entries = []
        self.cur = None
        self.last_key = None
        self.pending_comment = []
        self.pending_locations = []
        self.pending_flags = []

    @staticmethod
    def _error(lineno, message):
        raise ValueError(f"PO parse error at line {lineno}: {message}")

    def _new_entry(self, lineno):
        self.last_key = None
        entry = {
            "ctx": "",
            "msgid": "",
            "msgid_plural": None,
            "msgstr": "",
            "msgstr_plural": {},
            "has_ctx": False,
            "has_msgid": False,
            "has_msgid_plural": False,
            "has_msgstr": False,
            "comment": "\n".join(self.pending_comment),
            "locations": list(self.pending_locations),
            "flags": list(self.pending_flags),
            "start_line": lineno,
        }
        self.pending_comment = []
        self.pending_locations = []
        self.pending_flags = []
        self.cur = entry
        return entry

    @staticmethod
    def _complete(entry):
        return entry["has_msgid"] and (
            entry["has_msgstr"] or bool(entry["msgstr_plural"]))

    def _flush(self):
        entry = self.cur
        if entry is None:
            return
        if not self._complete(entry):
            if entry["has_msgid"]:
                self._error(entry["start_line"], "entry is missing its msgstr")
            self._error(entry["start_line"], "msgctxt without msgid")
        if entry["msgid"] or entry["msgstr"] or entry["msgstr_plural"]:
            self.entries.append(PoEntry(
                ctx=entry["ctx"],
                msgid=entry["msgid"],
                msgid_plural=entry["msgid_plural"],
                msgstr=entry["msgstr"],
                msgstr_plural=entry["msgstr_plural"],
                comment=entry["comment"],
                locations=entry["locations"],
                flags=entry["flags"],
                line=entry["start_line"],
            ))
        self.cur = None
        self.last_key = None

    def _append_continuation(self, value):
        key = self.last_key
        if isinstance(key, tuple):  # ("msgstr_plural", idx)
            self.cur["msgstr_plural"][key[1]] += value
        elif key == "msgid_plural":
            if self.cur["msgid_plural"] is None:
                self.cur["msgid_plural"] = value
            else:
                self.cur["msgid_plural"] += value
        else:
            self.cur[key] += value

    def _parse_comment(self, line, lineno):
        if self.cur is not None:
            if not self._complete(self.cur):
                self._error(lineno, "comment inside an incomplete entry")
            self._flush()
        self.last_key = None
        if line.startswith("#:"):
            for loc in line[2:].strip().split():
                if ":" in loc:
                    parts = loc.rsplit(":", 1)
                    if len(parts) == 2:
                        try:
                            self.pending_locations.append((parts[0], int(parts[1])))
                        except ValueError:
                            pass
        elif line.startswith("#."):
            self.pending_comment.append(line[2:].strip())
        elif line.startswith("#,"):
            for flag in line[2:].split(","):
                flag = flag.strip()
                if flag and flag not in self.pending_flags:
                    self.pending_flags.append(flag)

    def _parse_continuation(self, line, lineno):
        if self.cur is None or self.last_key is None:
            self._error(lineno, "unexpected string continuation")
        self._append_continuation(_parse_quoted(line, lineno))

    def _parse_field(self, line, lineno):
        self.last_key = None
        m = _MSGSTR_FORM_RE.match(line)
        if m:
            idx = int(m.group(1))
            value = _parse_quoted(m.group(2), lineno)
            if self.cur is None or not self.cur["has_msgid"]:
                self._error(lineno, f"msgstr[{idx}] without msgid")
            if self.cur["has_msgstr"]:
                self._error(lineno, f"msgstr[{idx}] mixed with msgstr")
            if idx in self.cur["msgstr_plural"]:
                self._error(lineno, f"duplicate msgstr[{idx}]")
            self.cur["msgstr_plural"][idx] = value
            self.last_key = ("msgstr_plural", idx)
            return

        m = _FIELD_RE.match(line)
        if not m or not m.group(2):
            self._error(lineno, f"unrecognized line: {line!r}")
        keyword = m.group(1)
        value = _parse_quoted(m.group(2), lineno)

        if keyword == "msgctxt":
            if self.cur is not None and self._complete(self.cur):
                self._flush()
            if self.cur is not None:
                if self.cur["has_ctx"]:
                    self._error(lineno, "duplicate msgctxt")
                if self.cur["has_msgid"] or self.cur["has_msgstr"]:
                    self._error(lineno, "msgctxt must precede msgid")
            entry = self.cur if self.cur is not None else self._new_entry(lineno)
            entry["has_ctx"] = True
            entry["ctx"] = value
            self.last_key = "ctx"
            return

        if keyword == "msgid":
            if self.cur is not None and self.cur["has_msgid"]:
                if self._complete(self.cur):
                    self._flush()
                else:
                    self._error(lineno, "duplicate msgid")
            entry = self.cur if self.cur is not None else self._new_entry(lineno)
            entry["has_msgid"] = True
            entry["msgid"] = value
            self.last_key = "msgid"
            return

        if keyword == "msgid_plural":
            if self.cur is None or not self.cur["has_msgid"]:
                self._error(lineno, "msgid_plural without msgid")
            if self.cur["has_msgid_plural"]:
                self._error(lineno, "duplicate msgid_plural")
            if self.cur["has_msgstr"] or self.cur["msgstr_plural"]:
                self._error(lineno, "msgid_plural after msgstr")
            self.cur["has_msgid_plural"] = True
            self.cur["msgid_plural"] = value
            self.last_key = "msgid_plural"
            return

        # msgstr
        if self.cur is None or not self.cur["has_msgid"]:
            self._error(lineno, "msgstr without msgid")
        if self.cur["has_msgstr"]:
            self._error(lineno, "duplicate msgstr")
        if self.cur["msgstr_plural"]:
            self._error(lineno, "msgstr mixed with msgstr[N]")
        self.cur["has_msgstr"] = True
        self.cur["msgstr"] = value
        self.last_key = "msgstr"

    def parse(self):
        for index, raw in enumerate(self.lines):
            lineno = index + 1
            line = raw.strip()
            if not line:
                if self.cur is not None:
                    self._flush()
                self.pending_comment = []
                self.pending_locations = []
                self.pending_flags = []
                self.last_key = None
                continue
            if line.startswith("#"):
                self._parse_comment(line, lineno)
                continue
            if line.startswith('"'):
                self._parse_continuation(line, lineno)
                continue
            self._parse_field(line, lineno)
        if self.cur is not None:
            self._flush()
        return self.entries


def read_po(path):
    """Read a PO file and return the list of PoEntry.

    Raises ValueError (message includes the 1-based line number) when the
    file has duplicate fields, malformed quoting, or lines whose entry
    boundary cannot be determined.
    """
    with open(path, "r", encoding="utf-8-sig") as f:
        lines = f.readlines()
    return _PoParser(lines).parse()


def write_po(path, entries, source_lang="en", target_lang="", project=""):
    """Write a PO file."""
    now = datetime.now().strftime("%Y-%m-%d %H:%M")

    with open(path, "w", encoding="utf-8") as f:
        # Header entry.
        f.write(f'# Translation file for {project}\n')
        f.write(f'# Copyright (C) {datetime.now().year}\n')
        f.write(f'#\n')
        f.write(f'msgid ""\n')
        f.write(f'msgstr ""\n')
        f.write(f'"Project-Id-Version: {project}\\n"\n')
        f.write(f'"Report-Msgid-Bugs-To: \\n"\n')
        f.write(f'"POT-Creation-Date: {now}\\n"\n')
        f.write(f'"PO-Revision-Date: {now}\\n"\n')
        f.write(f'"Last-Translator: \\n"\n')
        f.write(f'"Language-Team: {target_lang}\\n"\n')
        f.write(f'"Language: {target_lang}\\n"\n')
        f.write(f'"MIME-Version: 1.0\\n"\n')
        f.write(f'"Content-Type: text/plain; charset=UTF-8\\n"\n')
        f.write(f'"Content-Transfer-Encoding: 8bit\\n"\n')
        f.write(f'"X-Source-Language: {source_lang}\\n"\n')
        f.write(f'\n')

        # Entries.
        for e in entries:
            # Source location comment.
            if e.locations:
                locs = " ".join(f"{path}:{line}" for path, line in e.locations[:10])
                f.write(f"#: {locs}\n")

            # Translator comment.
            if e.comment:
                for cline in e.comment.split("\n"):
                    f.write(f"#. {cline}\n")

            # Flags (#, fuzzy, c-format, ...).
            if e.flags:
                f.write(f"#, {', '.join(e.flags)}\n")

            # msgctxt
            if e.ctx:
                f.write(f'msgctxt "{_escape(e.ctx)}"\n')

            # msgid
            f.write(f'msgid "{_escape(e.msgid)}"\n')

            # msgid_plural
            if e.msgid_plural:
                f.write(f'msgid_plural "{_escape(e.msgid_plural)}"\n')
                # msgstr[N]
                for idx in sorted(e.msgstr_plural.keys()):
                    f.write(f'msgstr[{idx}] "{_escape(e.msgstr_plural[idx])}"\n')
            else:
                # msgstr
                f.write(f'msgstr "{_escape(e.msgstr)}"\n')

            f.write("\n")


def get_header(entries):
    """Extract the metadata dictionary from the header entry."""
    for e in entries:
        if e.is_header:
            meta = {}
            for line in e.msgstr.split("\n"):
                if ":" in line:
                    key, _, val = line.partition(":")
                    meta[key.strip()] = val.strip()
            return meta
    return {}
