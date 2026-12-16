import argparse
from contextlib import nullcontext
from pathlib import Path
from collections.abc import Sequence
import sys
import io
import hashlib
import zstandard as zstd
import tomllib

parser = argparse.ArgumentParser(description="")
parser.add_argument("-i", "--input", type=Path, help="The path to the .dj dir")
parser.add_argument("-o", "--output", type=Path, default=None, help="The output file")
parser.add_argument(
    "-n",
    "--namespace",
    type=str,
    default="kura",
    help="The C++ namespace to generate with",
)
args = parser.parse_args()


def split_frontmatter(text: str) -> tuple[dict, str]:
    """
    Extracts frontmatter delimited by `---` (or `+++`) at the top of the file.
    Returns (metadata_dict, body_without_frontmatter).
    """
    normalized = text.replace("\r\n", "\n")

    if not (normalized.startswith("---\n") or normalized.startswith("+++\n")):
        return {}, text

    delim = normalized[:3]
    end_marker = f"\n{delim}\n"
    end_idx = normalized.find(end_marker, 4)

    if end_idx == -1 and normalized.endswith(f"\n{delim}"):
        end_idx = len(normalized) - 4
        body = ""
    elif end_idx != -1:
        body = normalized[end_idx + len(end_marker) :]
    else:
        raise ValueError(f"Unclosed frontmatter delimiter '{delim}'")

    raw_meta = normalized[4:end_idx]

    if delim == "+++":
        meta = tomllib.loads(raw_meta)
    else:
        meta = parse_simple_kv(raw_meta)

    return meta, body.lstrip("\n")


def parse_simple_kv(raw: str) -> dict:
    """
    Zero-dependency fallback parser for simple `key: value` YAML frontmatter
    (strings, booleans, and simple lists like `[a, b]`).
    """
    meta = {}
    for line in raw.splitlines():
        line = line.strip()
        if not line or line.startswith("#") or ":" not in line:
            continue
        k, _, v = line.partition(":")
        k, v = k.strip(), v.strip()
        if v.startswith("[") and v.endswith("]"):
            meta[k] = [
                item.strip().strip("\"'") for item in v[1:-1].split(",") if item.strip()
            ]
        elif v.lower() in ("true", "false"):
            meta[k] = v.lower() == "true"
        else:
            meta[k] = v.strip("\"'")
    return meta


def cpp_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")


class Entry:
    def __init__(self, meta):
        self.id = meta.get("id")
        self.code = meta.get("code")
        self.title = meta.get("title")
        self.severity = meta.get("severity")
        self.category = meta.get("category")
        self.tags = meta.get("tags", [])
        self.deprecated = meta.get("deprecated", False)
        self.description = meta.get("description")

    def __repr__(self) -> str:
        return f"Entry(code={self.code!r}, title={self.title!r}, description={self.description!r}, severity={self.severity!r}, since={self.since!r}, category={self.category!r}, tags={self.tags!r}, deprecated={self.deprecated!r})"


def main():
    dj_files = sorted(args.input.glob("*.dj"))

    entries = []  # (code, offset, length)
    for path in dj_files:
        raw_bytes = path.read_bytes()
        try:
            text = raw_bytes.decode("utf-8")
        except UnicodeDecodeError:
            continue

        try:
            meta, txt = split_frontmatter(text)
        except ValueError as ex:
            sys.exit(f"{path}: frontmatter error: {ex}")

        entry = Entry(meta)
        entries.append(entry)

    out = (
        args.output.open("w", encoding="utf-8")
        if args.output
        else nullcontext(sys.stdout)
    )
    with out as f:
        f.write("#include <array>\n")
        f.write("#include <cstdint>\n")
        f.write("\n")
        f.write('#include "compiler/diagnostic/diagnostic_code.h"\n')
        f.write("\n\n")
        f.write("namespace " + args.namespace + " {\n")

        f.write("// clang-format off\n")
        f.write("#define FOR_EACH_SYNTAX_DIAGNOSTIC(V) \\\n")
        idx = 1
        for entry in entries:
            f.write(f'  V({entry.id}, {idx}, "{cpp_escape(entry.description)}")')
            if idx < (len(entries)):
                f.write(" \\")
            idx = idx + 1
            f.write("\n")
        f.write("// clang-format on\n")

        f.write("} // namespace " + args.namespace + "\n")


if __name__ == "__main__":
    main()
