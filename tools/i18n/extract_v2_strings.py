"""The interface's texts, for a new language.

CyDAW 2 writes its interface texts inline, in French and English:
L("Lecture", "Play"). Another language translates the English. This script
gathers every pair from src/v2 and writes resources/i18n/v2/template.json:

    { "Play": "", ... }

The pairs it knows: those given to L, Ls and the functions taking a french
and an english text, a text chosen by a condition included, and those of the
tables (a struct with french and english members, an array of pairs) that are
given to L later.

To add a language (code xx):
  1. copy resources/i18n/v2/template.json to i18n/v2/xx.json beside
     "CyDAW 2.exe" and fill in the translations (an empty one keeps the
     English);
  2. copy resources/i18n/en.json (the engine's texts: node names, messages)
     to i18n/xx.json, translate its values, and set "language.name" to the
     language's own name ("Español");
  3. restart CyDAW 2: the language is in Options > Language.

Run again after the interface changes: an existing translation file is
merged (kept translations, new texts added empty) when given as an argument:

    python tools/i18n/extract_v2_strings.py [i18n/v2/xx.json ...]

With --check nothing is written: it fails when the template is not up to date.
"""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TEMPLATE = ROOT / "resources" / "i18n" / "v2" / "template.json"
# The engine's own tables are shown by the modules alone, always in English.
FOLDERS = [ROOT / "src" / "v2"]

TOKEN = re.compile(r'R"([^\s()\\]{0,16})\((?:.|\n)*?\)\1"|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|//[^\n]*|/\*(?:.|\n)*?\*/'
                   r"|[A-Za-z_]\w*|\d[\w.']*|::|->|\S")
OPEN = {"(": ")", "{": "}", "[": "]"}
FRENCH = ("french", "fr")
ENGLISH = ("english", "en")


def tokens_of(source):
    return [found.group(0) for found in TOKEN.finditer(source) if not found.group(0).startswith(("//", "/*"))]


def is_text(token):
    return token.startswith(('"', 'R"'))


def closing(tokens, start):
    """Where the bracket opened at `start` is closed."""
    depth = 0
    for index in range(start, len(tokens)):
        if tokens[index] in OPEN:
            depth += 1
        elif tokens[index] in OPEN.values():
            depth -= 1
            if depth == 0:
                return index
    return len(tokens)


def arguments(tokens, start):
    """What is between the bracket at `start` and its other end, by commas."""
    end = closing(tokens, start)
    parts, part, index = [], [], start + 1
    while index < end:
        if tokens[index] in OPEN:
            stop = closing(tokens, index)
            part += tokens[index:stop + 1]
            index = stop + 1
            continue
        if tokens[index] == ",":
            parts.append(part)
            part = []
        else:
            part.append(tokens[index])
        index += 1
    if part:
        parts.append(part)
    return parts


def unescape(literal):
    if literal.startswith("R"):
        return literal[literal.index("(") + 1:literal.rindex(")")]
    body = literal[1:-1]
    # \xNN escapes are UTF-8 bytes; the rest are the usual ones.
    raw = bytearray()
    index = 0
    while index < len(body):
        if body[index] == "\\" and index + 1 < len(body):
            following = body[index + 1]
            digits = re.match(r"[0-9a-fA-F]{1,2}", body[index + 2:]) if following == "x" else None
            if digits:
                raw.append(int(digits.group(0), 16))
                index += 2 + len(digits.group(0))
                continue
            raw += {"n": b"\n", "t": b"\t"}.get(following, following.encode("utf-8"))
            index += 2
            continue
        raw += body[index].encode("utf-8")
        index += 1
    return raw.decode("utf-8", errors="replace")


def texts_in(part):
    """The texts an argument may be: one, or those of a condition."""
    # The condition itself (before the ?) names no text to show.
    while "?" in part and not any(is_text(token) for token in part[:part.index("?")]):
        part = part[part.index("?") + 1:]
    texts, text = [], None
    for token in part:
        if is_text(token):
            text = (text or "") + unescape(token)
        else:
            if token not in ("?", ":", "(", ")") and not re.match(r"[\w.>=<!&|]|::|->", token):
                return []
            if text is not None:
                texts.append(text)
                text = None
    if text is not None:
        texts.append(text)
    return texts


def member_places(tokens, start):
    """In a struct opened at `start`: where its french and english members are."""
    end = closing(tokens, start)
    names, index, member = [], start + 1, []
    while index < end:
        token = tokens[index]
        if token in OPEN:
            stop = closing(tokens, index)
            # A function: no member of its own.
            if token == "(" or (token == "{" and ")" in member):
                member.append(")")
                index = stop + 1
                if index < end and tokens[index] != ";" and token == "{":
                    member = []
                continue
            index = stop + 1
            continue
        if token == ";":
            if member and ")" not in member and member[0] not in ("using", "static", "friend", "enum"):
                declared = member[:member.index("=")] if "=" in member else member
                names.append(declared[-1])
            member = []
        else:
            member.append(token)
        index += 1
    for french, english in zip(FRENCH, ENGLISH):
        if french in names and english in names:
            return names.index(french), names.index(english)
    return None


def collect(sources):
    texts = set()
    structs = {}
    takers = {"L": (0, 1), "Ls": (0, 1)}
    local_takers = {}

    def add(parts, places):
        if len(parts) > max(places):
            found = [texts_in(parts[place]) for place in places]
            if all(found):
                texts.update(text for text in found[1] if text.strip())

    def add_groups(tokens, start, places):
        """Every group of an initialiser that has both members."""
        end = closing(tokens, start)
        for index in range(start, end):
            if tokens[index] == "{":
                add(arguments(tokens, index), places)

    for path, tokens in sources.items():
        for index, token in enumerate(tokens):
            if token == "struct":
                named = tokens[index + 1] if index + 1 < len(tokens) and tokens[index + 1] != "{" else None
                start = index + 1 if named is None else index + 2
                if start >= len(tokens) or tokens[start] != "{":
                    continue
                places = member_places(tokens, start)
                if places is None:
                    continue
                if named:
                    structs[named] = places
                # Declared with what it holds: struct {...} items[] = {...}.
                after = closing(tokens, start) + 1
                while after < len(tokens) and tokens[after] not in (";", "{", "("):
                    after = closing(tokens, after) + 1 if tokens[after] == "[" else after + 1
                if after < len(tokens) and tokens[after] == "{":
                    add_groups(tokens, after, places)
            elif token == "(" and index > 0:
                # A function, or a lambda kept under a name, taking both texts.
                parts = arguments(tokens, index)
                names = [part[-1] if part else "" for part in parts]
                for french, english in zip(FRENCH, ENGLISH):
                    if french in names and english in names and all(
                            "char" in parts[names.index(name)] for name in (french, english)):
                        places = (names.index(french), names.index(english))
                        name = tokens[index - 1]
                        if name == "]":
                            back = index - 1
                            while back > 0 and tokens[back] != "=":
                                back -= 1
                            name = tokens[back - 1]
                        if re.match(r"[A-Za-z_]\w*$", name):
                            local_takers.setdefault(path, {})[name] = places

    for path, tokens in sources.items():
        known = {**takers, **local_takers.get(path, {})}
        # The arrays of pairs given to L in this file.
        shown = {tokens[index + 2] for index in range(len(tokens) - 3)
                 if tokens[index] in ("L", "Ls") and tokens[index + 1] == "(" and tokens[index + 3] == "["}
        pairs_shown = any(tokens[index:index + 6] in ([call, "(", "fr", ",", "en", ")"] for call in ("L", "Ls"))
                          for index in range(len(tokens) - 5))
        for index, token in enumerate(tokens[:-1]):
            if token in known and tokens[index + 1] == "(":
                add(arguments(tokens, index + 1), known[token])
            elif token in structs and tokens[index - 1] != "struct":
                # An array, a vector or one of them, up to its initialiser.
                start = index + 1
                while start < len(tokens) and tokens[start] not in (";", "{", "(", ")"):
                    start = closing(tokens, start) + 1 if tokens[start] == "[" else start + 1
                if start < len(tokens) and tokens[start] == "{":
                    add_groups(tokens, start, structs[token])
            elif token in shown and tokens[index + 1] == "[" or (pairs_shown and token == "order"):
                start = index + 1
                while start < len(tokens) and tokens[start] in ("[", "="):
                    start = closing(tokens, start) + 1 if tokens[start] == "[" else start + 1
                if start < len(tokens) and tokens[start] == "{":
                    add_groups(tokens, start, (0, 1))
    return texts


def english_texts():
    sources = {}
    for folder in FOLDERS:
        for path in sorted(folder.rglob("*")):
            if path.suffix in (".cpp", ".h", ".inc"):
                sources[path] = tokens_of(path.read_text(encoding="utf-8"))
    return sorted(collect(sources), key=lambda text: (text.casefold(), text))


def written(texts):
    return json.dumps(texts, ensure_ascii=False, indent=2) + "\n"


def main():
    texts = english_texts()
    template = written({text: "" for text in texts})
    if "--check" in sys.argv[1:]:
        current = json.loads(TEMPLATE.read_text(encoding="utf-8")) if TEMPLATE.exists() else {}
        missing = [text for text in texts if text not in current]
        gone = [text for text in current if text not in set(texts)]
        for text in missing[:20]:
            print("missing: %r" % text)
        for text in gone[:20]:
            print("not in the interface any more: %r" % text)
        print("%d texts, %d missing, %d gone" % (len(texts), len(missing), len(gone)))
        raise SystemExit(1 if missing or gone else 0)
    TEMPLATE.parent.mkdir(parents=True, exist_ok=True)
    TEMPLATE.write_text(template, encoding="utf-8")
    print("%d texts -> %s" % (len(texts), TEMPLATE))
    for argument in sys.argv[1:]:
        target = pathlib.Path(argument)
        existing = json.loads(target.read_text(encoding="utf-8")) if target.exists() else {}
        merged = {text: existing.get(text, "") for text in texts}
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(written(merged), encoding="utf-8")
        missing = sum(1 for value in merged.values() if not value)
        print("%s: %d texts, %d to translate" % (target, len(merged), missing))


if __name__ == "__main__":
    main()
