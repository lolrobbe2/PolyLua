#!/usr/bin/env python3
"""Embed a directory tree into a generated C++ translation unit.

Example:
    python tools/embed_resources.py --input runtime-assets \
        --output runtime/packaging/embedded_resources.generated.cpp

Recommended LuaRocks layout below the input directory:
    rocks/<runtime-target-id>/share/lua/<lua-version>/...
    rocks/<runtime-target-id>/lib/lua/<native-module-version>/...

The runtime extracts these resources to its cache before starting the selected
adapter, allowing native modules to be loaded from disk by the operating system.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path, PurePosixPath


def cpp_string(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    escaped = escaped.replace("\n", "\\n").replace("\r", "\\r")
    return f'"{escaped}"'


def format_bytes(data: bytes) -> str:
    if not data:
        return ""
    return ", ".join(f"0x{byte:02x}" for byte in data)


def generate(input_directory: Path, output_file: Path) -> None:
    root = input_directory.resolve()
    if not root.is_dir():
        raise SystemExit(f"Input directory does not exist: {root}")

    resources: list[tuple[str, bytes]] = []
    for source in sorted(path for path in root.rglob("*") if path.is_file()):
        relative = PurePosixPath(source.relative_to(root).as_posix())
        resources.append((str(relative), source.read_bytes()))

    bundle_hash = hashlib.sha256()
    for name, data in resources:
        bundle_hash.update(name.encode("utf-8"))
        bundle_hash.update(b"\0")
        bundle_hash.update(len(data).to_bytes(8, "little"))
        bundle_hash.update(data)
    bundle_id = bundle_hash.hexdigest()[:32]

    lines = [
        '#include "embedded_resources.hpp"',
        "",
        "#include <array>",
        "",
        "namespace polylua::runtime::packaging",
        "{",
        "namespace",
        "{",
    ]

    for index, (_, data) in enumerate(resources):
        if data:
            lines.append(
                f"constexpr std::array<unsigned char, {len(data)}> "
                f"resource_{index}{{{{{format_bytes(data)}}}}};"
            )
        else:
            lines.append(f"constexpr std::array<unsigned char, 0> resource_{index}{{}};")

    lines.append(
        f"constexpr std::array<EmbeddedResource, {len(resources)}> resources{{{{"
    )
    for index, (name, data) in enumerate(resources):
        lines.append(
            f"    {{{cpp_string(name)}, resource_{index}.data(), {len(data)}U}},"
        )
    lines.extend(
        [
            "}};",
            "} // namespace",
            "",
            "std::span<const EmbeddedResource> embedded_resources() noexcept",
            "{",
            "    return resources;",
            "}",
            "",
            "std::string_view embedded_resource_bundle_id() noexcept",
            "{",
            f"    return {cpp_string(bundle_id)};",
            "}",
            "",
            "const EmbeddedResource* find_embedded_resource(std::string_view path) noexcept",
            "{",
            "    for (const EmbeddedResource& resource : embedded_resources())",
            "    {",
            "        if (resource.path == path)",
            "            return &resource;",
            "    }",
            "    return nullptr;",
            "}",
            "} // namespace polylua::runtime::packaging",
            "",
        ]
    )

    output_file.parent.mkdir(parents=True, exist_ok=True)
    output_file.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print(f"Embedded {len(resources)} resource(s) into {output_file}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="directory of resources to embed")
    parser.add_argument("--output", type=Path, required=True, help="generated C++ output file")
    arguments = parser.parse_args()
    generate(arguments.input, arguments.output)


if __name__ == "__main__":
    main()
