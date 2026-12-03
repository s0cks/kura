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
parser.add_argument(
    "-p", "--prelude", type=Path, default=None, help="The path to the prelude"
)
parser.add_argument("-r", "--rules-dir", type=Path, help="The path to the .dj dir")
parser.add_argument("-o", "--output", type=Path, default=None, help="The output file")
parser.add_argument(
    "-n",
    "--namespace",
    type=str,
    default="kura::lint::detail",
    help="The C++ namespace to generate with",
)
args = parser.parse_args()


def get_prelude_bytes():
    raw_bytes = args.prelude.read_bytes()
    cctx = zstd.ZstdCompressor(level=19)
    return cctx.compress(bytes(raw_bytes)), len(raw_bytes)


def cpp_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")


def main():
    rule_files = sorted(args.rules_dir.glob("*.scm"))
    prelude, prelude_len = get_prelude_bytes()

    raw_blob = bytearray()
    entries = []  # (code, offset, length)
    for path in rule_files:
        raw_bytes = path.read_bytes()
        try:
            text = raw_bytes.decode("utf-8")
        except UnicodeDecodeError:
            continue

        body = text.encode("utf-8")

        offset = len(raw_blob)
        raw_blob.extend(body)
        entries.append((path.stem, offset, len(body)))

    cctx = zstd.ZstdCompressor(level=19)
    compressed = cctx.compress(bytes(raw_blob))

    out = (
        args.output.open("w", encoding="utf-8")
        if args.output
        else nullcontext(sys.stdout)
    )
    with out as f:
        f.write("#include <cstdint>\n")
        f.write("#include <span>\n")
        f.write("#include <array>\n")
        f.write("#include <string_view>\n")
        f.write('#include "linter/linter.h"\n\n')
        f.write(f"namespace {args.namespace} {{\n")
        f.write("namespace rules {\n")

        f.write(f"alignas(8) const uint8_t kBlob[{len(compressed)}] = {{\n")
        for i in range(0, len(compressed), 16):
            chunk = ", ".join(f"0x{b:02x}" for b in compressed[i : i + 16])
            f.write(f"    {chunk},\n")
        f.write("};\n")
        f.write(
            "auto compressed() -> const std::span<const uint8_t> { return kBlob; }\n"
        )
        f.write(f"auto uncompressed_size() -> size_t {{ return {len(raw_blob)}u; }}\n")

        f.write(f"const std::array<LinterRule, {len(entries)}> kIndex = {{\n")
        for code, offset, length in entries:
            f.write(f'    LinterRule{{"{cpp_escape(code)}", {offset}u, {length}u}},\n')
        f.write("};\n")
        f.write(
            "auto rule_index() -> const std::span<const LinterRule> { return kIndex; }\n"
        )
        f.write("}\n\n")

        f.write("namespace prelude {\n")

        f.write(f"alignas(8) const uint8_t kPreludeBlob[{len(prelude)}] = {{\n")
        for i in range(0, len(prelude), 16):
            chunk = ", ".join(f"0x{b:02x}" for b in prelude[i : i + 16])
            f.write(f"    {chunk},\n")
        f.write("};\n")

        f.write(
            "auto compressed() -> const std::span<const uint8_t> { return kPreludeBlob; }\n"
        )
        f.write(f"auto uncompressed_size() -> size_t {{ return {prelude_len}u; }}\n")

        f.write("}\n")
        f.write(f"}} // namespace {args.namespace}\n")


if __name__ == "__main__":
    main()
