"""Compares languages/*.json with the texts in the source: python tools/check_languages.py [--fill]

Reports texts that a language lacks or no longer needs, and translations that take other arguments than the English text
(LudoLens shows those in English). With --fill, adds what is missing with an empty translation, to be written there, and
removes what is no longer needed.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TEXT = r'"(?:[^"\\]|\\.)*"'
TEXTS = rf"{TEXT}(?:\s*{TEXT})*"
CHINESE = re.compile("[\u3000-\u9fff\uff00-\uffef]")


def unquote(source):
    joined = "".join(t[1:-1] for t in re.findall(TEXT, source))
    return re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), joined)


def in_source():
    """The English texts: those in tr(), and those in tables, which are followed by their Chinese version."""
    found = {}
    for file in sorted((ROOT / "src").rglob("*")):
        if file.suffix not in (".cpp", ".h") or file.name in ("language.h", "selftest.cpp"):
            continue
        source = re.sub(r"(?m)^\s*//.*$", "", file.read_text(encoding="utf-8"))
        for m in re.finditer(rf"(\btr\(\s*)?({TEXTS})\s*,\s*(?=({TEXTS}))", source):
            english, chinese = unquote(m[2]), unquote(m[3])
            if (m[1] or CHINESE.search(chinese)) and not CHINESE.search(english):
                found.setdefault(english, file.name)
    return found


def shape(text):
    """The same as lens::language::shape."""
    text, mark, name = text.partition("###")
    return re.findall(r"%[0-9.+\-# lhzjtI]*[^0-9.+\-# lhzjtI]?", text), mark + name


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    fill, wrong = "--fill" in sys.argv, 0
    source = in_source()
    for file in sorted((ROOT / "languages").glob("*.json")):
        language = json.loads(file.read_text(encoding="utf-8"))
        texts = language["texts"]
        missing = [t for t in source if not texts.get(t)]
        unused = [t for t in texts if t not in source]
        broken = [t for t in source if texts.get(t) and shape(t) != shape(texts[t])]
        print(f"{file.name}: {len(source) - len(missing)} of {len(source)}")
        for what, list_ in ("missing", missing), ("not used", unused), ("other arguments", broken):
            wrong += len(list_)
            for text in list_:
                print(f"  {what}: {text!r}" + (f" ({source[text]})" if text in source else ""))
        if fill and (missing or unused):
            language["texts"] = {t: texts.get(t, "") for t in source}
            file.write_text(json.dumps(language, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    return wrong != 0


if __name__ == "__main__":
    sys.exit(main())
