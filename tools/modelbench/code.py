"""Finding, cutting out and replacing definitions in C, Lisp, Amae and
Makefile sources, and pulling the code out of a model's answer. Shared by
the measurement (run.py, score.py) and, through the same rules, by the
in-kernel candidate path."""
import re


def _c_def_start(text, name):
    m = re.search(r"(?m)^[A-Za-z_][^;{}()\n]*\b" + re.escape(name) + r"\s*\([^;{}]*\)\s*\{", text)
    return m.start() if m else -1


def _match_close(text, i, open_ch, close_ch):
    depth = 0
    in_str = None
    j = i
    while j < len(text):
        ch = text[j]
        if in_str:
            if ch == "\\":
                j += 2
                continue
            if ch == in_str:
                in_str = None
        elif ch in "\"" or (ch == "'" and open_ch == "{"):
            in_str = ch
        elif open_ch == "(" and ch == ";":
            nl = text.find("\n", j)
            j = len(text) if nl < 0 else nl
            continue
        elif open_ch == "{" and text.startswith("/*", j):
            k = text.find("*/", j + 2)
            j = len(text) if k < 0 else k + 2
            continue
        elif open_ch == "{" and text.startswith("//", j):
            nl = text.find("\n", j)
            j = len(text) if nl < 0 else nl
            continue
        elif ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    return -1


def find_def(text, name, kind):
    """(start, end) of the definition of `name`, or None."""
    if kind == "c":
        s = _c_def_start(text, name)
        if s < 0:
            return None
        e = _match_close(text, text.index("{", s), "{", "}")
        return (s, e) if e > 0 else None
    if kind == "lisp":
        m = re.search(r"(?mi)^\((defun|defmacro)\s+" + re.escape(name) + r"[\s)]", text)
        if not m:
            return None
        e = _match_close(text, m.start(), "(", ")")
        return (m.start(), e) if e > 0 else None
    if kind == "amae":
        m = re.search(r"(?m)^ritual\s+" + re.escape(name) + r"\b[^\n]*\n", text)
        if not m:
            return None
        e = re.compile(r"(?m)^end[ \t]*$").search(text, m.end())
        return (m.start(), e.end()) if e else None
    if kind == "make":
        m = re.search(r"(?m)^" + re.escape(name) + r"\b[^\n]*\n((?:\t[^\n]*\n)*)", text)
        return (m.start(), m.end()) if m else None
    raise ValueError(kind)


def show(text, name, kind):
    """The text of a definition, with its first line number."""
    if name.startswith("@"):
        name, kind = name[1:], "make"
    r = find_def(text, name, kind)
    if not r:
        raise KeyError(name)
    return text[: r[0]].count("\n") + 1, text[r[0]: r[1]]


def lisp_forms(text):
    """The balanced top-level forms of Lisp text, in order, as strings.
    Prose between and around them is dropped; strings, ; and #| |# comments
    and #\\( character literals do not count as parentheses; a form that is
    not closed at the end of the text (an answer cut off) is dropped."""
    forms, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == "(":
            start, depth, j = i, 0, i
            while j < n:
                d = text[j]
                if d == ";":
                    k = text.find("\n", j)
                    j = n if k < 0 else k
                    continue
                if text.startswith("#|", j):
                    k = text.find("|#", j + 2)
                    j = n if k < 0 else k + 2
                    continue
                if d == "#" and text.startswith("#\\", j):
                    j += 3
                    continue
                if d == '"':
                    j += 1
                    while j < n and text[j] != '"':
                        j += 2 if text[j] == "\\" else 1
                    j += 1
                    continue
                if d == "(":
                    depth += 1
                elif d == ")":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            if j >= n:
                break
            forms.append(text[start:j + 1])
            i = j + 1
        elif c == ";":
            k = text.find("\n", i)
            i = n if k < 0 else k
        else:
            i += 1
    return forms


def lisp_code(text):
    """The definitions in a model's Lisp text, without the prose around them
    and without example calls; the text itself when it holds no form."""
    forms = lisp_forms(text)
    defs = [f for f in forms if re.match(r"\(\s*(def[a-z-]*|define-[a-z-]+)[\s)]", f, re.I)]
    out = defs or forms
    return "\n\n".join(out) + "\n" if out else text


def code_block(answer, prefer=()):
    """The code of a model answer: the first fenced block (of a preferred
    language if there is one), else the whole answer without prose. For a
    Lisp preference a block that holds no Lisp form is passed over."""
    answer = re.sub(r"(?s)<think>.*?</think>", "", answer)
    blocks = []
    for lang, rest, body in re.findall(r"(?s)```([A-Za-z0-9_+-]*)([^\n]*)\n(.*?)(?:```|$)", answer):
        if rest.strip():
            # code that starts on the fence line itself: ```ritual f x
            body, lang = lang + rest + "\n" + body, ""
        blocks.append((lang, body))
    if blocks and "lisp" in prefer:
        with_forms = [(lang, body) for lang, body in blocks if lisp_forms(body)]
        blocks = with_forms or blocks
    if blocks:
        for lang, body in blocks:
            if lang.lower() in prefer:
                return body
        return blocks[0][1]
    return answer


def defined_names(block, kind):
    if kind == "c":
        return re.findall(r"(?m)^[A-Za-z_][^;{}()\n]*?\b([A-Za-z_]\w*)\s*\([^;{}]*\)\s*\{", block)
    if kind == "lisp":
        return re.findall(r"(?mi)^\s*\((?:defun|defmacro)\s+([^\s()]+)", block)
    if kind == "amae":
        return re.findall(r"(?m)^ritual\s+(\w+)", block)
    return []


def clean_block(block, kind):
    if kind == "lisp":
        return lisp_code(block)
    if kind == "c":
        block = re.sub(r"(?m)^\s*#\s*include[^\n]*\n", "", block)
    if kind == "amae":
        block = re.sub(r"(?m)^written by[^\n]*\n", "", block)
        block = re.sub(r"(?m)^(deterministic|learn [^\n]*)\n", "", block)
    return block.strip("\n") + "\n"


def put_def(text, name, block, kind):
    """Replace the definition of `name` with `block`, or add the block at the
    end of the file if `name` is not defined yet."""
    r = find_def(text, name, kind)
    if r:
        return text[: r[0]] + block.rstrip("\n") + text[r[1]:]
    return text.rstrip("\n") + "\n\n" + block
