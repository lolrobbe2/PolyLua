# PolyLuaRuntime

`PolyLuaRuntime` is the user-facing executable for the PolyLua workspace. It is an application host around the existing core, adapters and translators. It does not duplicate or modify VM state structures or translator implementation.

## Commands

```text
polylua run <script.lua> [--target ID] [--jit | --interpreter | --jit-threshold N] [--rocks-tree DIR]
polylua targets
polylua dap [--host ADDRESS] [--port PORT]
polylua rocks path [--target ID] [--rocks-tree DIR]
polylua rocks install <file.all.rock> [--target ID] [--project DIR] [--rocks-tree DIR]
polylua --version
polylua --help
```

The initial build registers `lua50-x64`, which uses adapter `lua50`, translator `lua50-x64-asmjit`, and LuaRocks directory version `5.0`. JIT compilation is enabled by default at threshold 1; `--interpreter` uses the maximum 32-bit threshold.

`dap` starts the existing dependency-free DAP TCP server. It implements the DAP handshake (`initialize`, `initialized`, and `configurationDone`) and rejects execution-control requests until a VM debug-session adapter is added. The default bind address is loopback. The current transport does not authenticate remote clients; do not bind it to an untrusted network.

## Adding adapters and translators

The runtime does not make the executable itself depend directly on one Lua version. A selectable runtime target represents one concrete **adapter + translator** combination:

- `IRuntimeTarget` describes the target and implements script loading/execution.
- `RuntimeTargetMetadata` declares stable target, adapter and translator IDs, the LuaRocks version directory, custom module subdirectories, a native-module ABI directory token, and the package-path environment variable names.
- `RuntimeTargetRegistry` owns the available targets. `polylua targets` lists them, and `run --target ID` selects one.
- `register_builtin_targets()` is the explicit registration point. Each future adapter/translator project can add a target implementation and register it there. No global static-constructor registration is needed.

A target's `lua_rocks_version` is independent of its CLI ID and translator ID. For example, two translators over the same Lua ABI can use the same LuaRocks version directory; another adapter can declare a different one. Targets with incompatible native module ABIs can set `native_module_version` to isolate their C modules while continuing to share pure-Lua modules. The package subsystem uses this metadata instead of hard-coding `5.0`.

The current runner uses process environment variables (`LUA_PATH` and `LUA_CPATH`). That is appropriate for the current one-target-per-process command model. Running multiple incompatible Lua targets concurrently in one process will require adapter-specific per-state package-path configuration rather than mutating process environment variables.

## LuaRocks tree integration and installation

The runtime discovers trees in this order:

1. Repeated `--rocks-tree DIR` arguments.
2. The embedded tree for the selected target, when resources include `rocks/<target-id>/...`.
3. Directories listed in `POLYLUA_ROCKS_TREE` (semicolon-delimited on Windows, colon-delimited on POSIX).
4. The project directory's `.luarocks` tree.
5. The user's `~/.luarocks` tree (or `%USERPROFILE%\\.luarocks` on Windows).

For every tree, the selected target's Lua version is inserted into the conventional Lua module paths. Native-module paths use `native_module_version` when declared, or fall back to the Lua version:

- `share/lua/<version>/?.lua`
- `share/lua/<version>/?/init.lua`
- `lib/lua/<native-module-version>/?.so`, `?.dylib`, or `?.dll` depending on platform

Existing path values are preserved after the discovered patterns. When no existing value is present, `;;` is appended so the Lua runtime can expand its normal default search path. Run `polylua rocks path --target ID` to inspect the effective paths.

PolyLua includes a small installer for **local LuaRocks pure-Lua `.all.rock` archives**. It does not require the LuaRocks executable or a compiler:

```sh
polylua rocks install ./vendor/dkjson-2.8-1.all.rock
polylua rocks install ./vendor/dkjson-2.8-1.all.rock --project ./MyProject
polylua rocks install ./vendor/dkjson-2.8-1.all.rock --rocks-tree ./MyProject/.luarocks
```

The archive must be a standard ZIP `.all.rock` containing one root `.rockspec`, `rock_manifest`, and Lua files under `lua/`. The installer reads the simple top-level `package` and `version` string assignments from the rockspec; it does not execute the rockspec as Lua. Installed modules go to `share/lua/<target-version>`, and the rockspec and `rock_manifest` go to the conventional `lib/luarocks/rocks-<target-version>/<package>/<version>` metadata directory. ZIP stored and DEFLATE entries are supported, CRCs are checked, and archive paths are validated before writing.

The first installer deliberately rejects non-empty runtime dependency tables, native libraries (`lib/`), command binaries (`bin/`), source rocks (`.src.rock`), and platform-specific binary rocks. It does not fetch manifests, resolve package names, download files, evaluate arbitrary rockspec Lua, compile C modules, or run build hooks. Dependencies must be installed separately, and the user must select a `.all.rock` compatible with the target Lua language/runtime. This is a safe offline first step, not a complete LuaRocks replacement. No PolyLua-specific package or dependency file format is introduced.

The current project runner uses the project `.luarocks` directory by default. `--rocks-tree` selects an explicit installation tree; for repeated values the first tree is the install destination. Project-configured `rocksTrees` remain additional runtime search trees and do not silently change the install destination. `--project` selects the project whose runtime target and local `.luarocks` directory are used.

For Lua 5.0, pure-Lua modules still need to be compatible with Lua 5.0's language/runtime. The `.all.rock` extension indicates a pure-Lua, platform-independent rock; it does not guarantee compatibility with every Lua version. Native modules must match the selected adapter's Lua C ABI, OS and architecture and are not installed by this limited installer.

## Managed services

`runtime/services` contains `IManagedService` and `ServiceManager`. The DAP endpoint is hosted as a managed service today. A future language server can implement the same lifecycle and run alongside DAP without placing its event loop in `main.cpp` or `RuntimeApplication`.

## Single-executable packaging

`runtime/packaging` provides an embedded resource catalog and a safe materializer. The standard-library-only Python tool embeds files as byte arrays in a generated C++ translation unit.

Example asset layout:

```text
runtime-assets/
  defaults/config.json
  language-server/...
  rocks/
    lua50-x64/
      share/lua/5.0/...
      lib/lua/<native-module-version>/...
    future-lua-target/
      share/lua/<version>/...
      lib/lua/<native-module-version>/...
```

Generate the resource source before building:

```sh
python tools/embed_resources.py \
    --input runtime-assets \
    --output runtime/packaging/embedded_resources.generated.cpp
```

At runtime the executable materializes embedded resources below a content-identified bundle directory in the platform cache (overridable with `POLYLUA_RESOURCE_CACHE`), so different resource builds do not overwrite each other's native modules. Embedded native modules are extracted because the operating system's dynamic loader needs a filesystem path. The extracted tree for a selected target is then added to that target's LuaRocks search roots.

`PolyLuaRuntime` links the PolyLua, translator and debugger static libraries into the executable. On Linux the Premake configuration statically links GCC/Clang support runtimes where available. A fully static executable is still platform/toolchain dependent: operating-system libraries and native rock modules may remain separate. The embedding pipeline is the foundation for packaging those resources, not a claim that arbitrary native dependencies can be loaded directly from memory.

## Project layout

- `runtime/main.cpp` — executable entry point.
- `runtime/app` — application lifecycle and command dispatch.
- `runtime/cli` — command-line parsing.
- `runtime/targets` — adapter/translator target abstraction and registry.
- `runtime/lua` — existing Lua 5.0 script execution bridge.
- `runtime/debugger` — DAP endpoint host.
- `runtime/services` — managed service lifecycle for DAP, future LSP, and other long-running services.
- `runtime/packages` — target-specific LuaRocks tree discovery, search paths and pure-Lua rock installation.
- `runtime/packaging` — embedded resource catalog and extraction.
- `runtime/tests` — Catch2 tests for registry, service lifecycle, package paths and rock installation.
