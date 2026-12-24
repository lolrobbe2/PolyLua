# PolyLua project-support source package

This package adds project configuration, upward project discovery, project-aware `run`, source search paths, and Lua global entry-point invocation to the current `lolrobbe2/PolyLua` `main` branch.

It is a source replacement/addition package, not a complete checkout. Copy the files into the matching paths in your repository. `premake5.lua` already includes `runtime/**.hpp` and `runtime/**.cpp`, so no Premake edit is needed for these additions.

## Files

### New files

- `runtime/project/project_config.hpp/.cpp`
- `runtime/project/project_discovery.hpp/.cpp`
- `runtime/tests/project_config_tests.cpp`
- `runtime/tests/project_discovery_tests.cpp`
- `runtime/tests/project_command_line_tests.cpp`

### Replace existing files

- `runtime/cli/command_line.hpp/.cpp`
- `runtime/targets/runtime_target.hpp`
- `runtime/targets/lua50_runtime_target.hpp/.cpp`
- `runtime/lua/lua_script_runner.hpp/.cpp`
- `runtime/app/runtime_application.cpp`

## Project file

Create `polylua.project.json` at the project root:

```json
{
  "name": "MyGame",
  "version": "1.0.0",
  "runtime": {
    "target": "lua50-x64"
  },
  "entry": {
    "file": "main.lua",
    "mode": "call-main",
    "function": "main"
  },
  "debug": {
    "enabled": true,
    "host": "127.0.0.1",
    "port": 4711
  },
  "packages": {
    "luarocks": true,
    "rocksTrees": ["vendor/rocks"]
  },
  "paths": {
    "source": ["src"]
  }
}
```

Supported fields:

- `name`, `version`: display metadata.
- `runtime.target`: registered adapter/translator target ID. Defaults to `lua50-x64`.
- `entry.file`: project-relative Lua file. Defaults to `main.lua`.
- `entry.mode`: `chunk` or `call-main`. Defaults to `call-main`.
- `entry.function`: global Lua function name, defaults to `main`.
- `debug.enabled`, `debug.host`, `debug.port`: project debug defaults reserved for the VS Code launch integration.
- `packages.luarocks`: whether project runs should apply LuaRocks environment paths. Defaults to `true`.
- `packages.rocksTrees`: additional tree roots, absolute or relative to the project root.
- `paths.source`: project-relative source roots. Each adds `?.lua` and `?/init.lua` patterns to the selected target's `LUA_PATH` variable.

The `entry.file` and `paths.source` paths reject absolute paths and `..` path components. The project loader accepts only the schema above; unknown JSON fields are ignored for forward-compatible additions.

## Entry-point semantics

`chunk` executes the file's top-level chunk once and does not call another function.

`call-main` executes the top-level chunk first, then looks up the configured **global** function and invokes it with no arguments. A typical `main.lua` is:

```lua
local function initialize()
    print("Initializing")
end

function main()
    initialize()
    print("Application started")
end
```

The `main` function must be global (`function main() ... end`), not `local function main()`.

Errors loading the chunk, executing the chunk, resolving the entry function, or invoking the entry function produce distinct non-zero exit codes and diagnostics.

## Project discovery and CLI

Discovery searches upward from the supplied directory or Lua file. An explicit `polylua.project.json` anywhere in the ancestor chain takes precedence over implicit discovery. If no project file exists, the nearest ancestor containing `main.lua` becomes an implicit project with `call-main` entry semantics.

Examples:

```sh
# Discover polylua.project.json or main.lua from the current directory
polylua run

# Select a project explicitly
polylua run --project ./MyGame

# Override the project's target
polylua run --project ./MyGame --target lua50-x64 --interpreter

# Run one script directly (chunk semantics unless it is the configured entry file)
polylua run ./tools/generate.lua
```

When a project is discovered, `runtime.target` is used unless `--target` was explicitly supplied. CLI `--rocks-tree` entries are combined with project `packages.rocksTrees`. Project source paths are prepended to the selected target's `LUA_PATH`, preserving its existing value and Lua's default search path expansion.

## Current VS Code extension state

The checked-in `luadap-vscode` extension currently only contributes an `attach` configuration and connects to an already-running TCP DAP server. The `debug` section in this project schema records intended project defaults but is not yet consumed by the extension. The next integration step is to add a `launch` request to the extension, spawn `polylua run --project <root> --dap...` (or a dedicated runtime session command), and attach the DAP client to the endpoint it reports. This source package does not claim that F5 launch support is already implemented.

## Build integration

The current Premake script has recursive runtime source/test globs, so the new `.cpp` files are included automatically. Build and run `PolyLuaRuntime_Tests` after copying these files. I did not run a build against the full repository in this environment; the code has not been compiled against your local Lua 5.0 submodule or Windows toolchain here.
