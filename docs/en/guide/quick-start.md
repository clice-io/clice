# Quick Start

## Editor Plugins

clice implements the [Language Server Protocol](https://microsoft.github.io/language-server-protocol). Any editor that supports this protocol can work with clice to provide features like `code completion`, `diagnostics`, `hover`, `semantic highlighting`, and more.

Beyond the standard protocol, clice also supports some protocol extensions. For better integration, using a dedicated clice plugin is recommended.

See [Editor Setup](./editors.md) for per-editor instructions: official plugins for Visual Studio Code, Neovim and Zed, plus configuration snippets for editors with generic LSP clients (Helix, Emacs, Sublime Text, Kate, Vim).

## Installation

### Conda / Pixi

Install the stable release from the [clice Conda channel](https://conda.clice.io) on Linux (glibc 2.17+), macOS (13+) or Windows (requires pixi >= 0.40, conda >= 24.5 or mamba >= 2.0):

```shell
pixi global install -c https://conda.clice.io clice
conda install -c https://conda.clice.io clice
```

Or add the channel to `pixi.toml`:

```toml
[workspace]
channels = ["conda-forge", "https://conda.clice.io"]

[dependencies]
clice = "*"
```

### Nix

Use the [clice-io/nix](https://github.com/clice-io/nix) flake for prebuilt `clice` (stable), `clice-nightly` and `xclang` packages on Linux (x64, ARM64) and macOS (x64, ARM64) (requires Nix with `nix-command` and `flakes` enabled):

```shell
nix run github:clice-io/nix -- --version
nix shell github:clice-io/nix
```

To add `clice` to a project's `devShell` (either via `clice.packages.${system}.clice` or via `overlays.default`, which provides `clice`, `clice-nightly` and `xclang`):

```nix
{
  inputs = {
    # Intel macOS (x86_64-darwin): use "github:NixOS/nixpkgs/nixpkgs-26.05-darwin".
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    clice.url = "github:clice-io/nix";
  };

  outputs = { nixpkgs, clice, ... }:
    let
      system = "x86_64-linux"; # or aarch64-linux, aarch64-darwin, x86_64-darwin
      pkgs = import nixpkgs {
        inherit system;
        overlays = [ clice.overlays.default ];
      };
    in {
      devShells.${system}.default = pkgs.mkShell {
        packages = [
          pkgs.clice
          # pkgs.clice-nightly
          # pkgs.xclang
        ];
      };
    };
}
```

### Download Prebuilt Binary

Download the latest binary from the [Releases](https://github.com/clice-io/clice/releases) page.

On Linux, the `linux-gnu` packages need glibc 2.17 or newer. The `linux-musl` ones are static programs, which run on any Linux: on Alpine and other musl systems, and on NixOS and Guix without patching.

### Build from Source

See [build from source](./build.md) for detailed instructions.

## Project Setup

For clice to correctly understand your code (e.g., find header file locations), you need to provide a `compile_commands.json` file, also known as a [compilation database](https://clang.llvm.org/docs/JSONCompilationDatabase.html). The compilation database provides compilation options for each source file.

By default, clice loads every `compile_commands.json` in the project's root directory and its immediate subdirectories (e.g. `build/`), and those in the directories between a file you open and the root, so a database deeper in the tree loads the first time a file in its directory, or below it, is opened. A subdirectory with a `clice.toml`, `.clice/clice.toml` or `.clice/clice.local.toml` of its own is a separate project, whose databases the outer one never loads. This discovery turns off as soon as any rule sets `compile_commands` or `default_command`. The [Configuration Guide](./config-guide.md#compile-commands) shows how to name the databases in `clice.toml`, and how to compile files that have no database entry.

### CMake

Add `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` during configuration:

```shell
cmake -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

This generates `compile_commands.json` in the `build` directory.

::: warning
This option only works with Makefile and Ninja generators. For other generators (e.g., Visual Studio), use an alternative approach below.
:::

### Bazel

Use the `compdb` module of clice's Bazel registry. Add the registry and the module to the project:

```
# .bazelrc
common --registry=https://raw.githubusercontent.com/bazelbuild/bazel-central-registry/main/
common --registry=https://bazel.clice.io/
```

```python
# MODULE.bazel
bazel_dep(name = "compdb", version = "0.1.0", dev_dependency = True)
```

Then write `compile_commands.json` beside `MODULE.bazel`:

```bash
bazel run @compdb//:refresh -- --output_groups=+compilation_prerequisites_INTERNAL_
```

It covers `//...`; targets after `--` narrow it. The added output group builds what the commands read but do not build: the generated headers and the `_virtual_includes` directories through which Bazel exposes a library's headers. Without it, those headers are missing until something else builds them, and every file including them reports them not found.

### Visual Studio

For CMake projects in Visual Studio (2019 16.1+), configure in `CMakeSettings.json`:

```json
{
  "configurations": [
    {
      "name": "x64-Debug",
      "generator": "Ninja",
      "buildRoot": "${projectDir}\\build",
      "cmakeCommandArgs": "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
    }
  ]
}
```

For MSBuild projects (`.vcxproj`), use [Clang Power Tools](https://github.com/Caphyon/clang-power-tools) in Visual Studio or [MsBuildCompileCommandsJson](https://github.com/0xabu/MsBuildCompileCommandsJson) on the command line to export the compilation database.

### Makefile

Use [bear](https://github.com/rizsotto/Bear) to intercept compilation commands:

```bash
bear -- make
```

Run `make clean` before `bear -- make` to ensure all commands are captured.

### Meson

Meson generates a compilation database automatically:

```bash
meson setup build
```

### Xmake

```bash
xmake project -k compile_commands --lsp=clangd build
```

Or configure the Xmake VS Code extension to auto-generate:

```json
"xmake.compileCommandsDirectory": "build"
```

### Others

For any other build system, use [Bear](https://github.com/rizsotto/Bear) (intercepts compiler calls during the build) or [compiledb](https://github.com/nickdiego/compiledb) (parses verbose build logs) to generate `compile_commands.json`.

## Pre-build the Index (Optional)

Background indexing starts automatically when you open the project in an
editor. For large projects you can also build the index ahead of time from
the command line:

```bash
clice index --workspace /path/to/project
```

The run is resumable — interrupting it with Ctrl-C saves progress, and the
next invocation continues where it left off instead of starting over.
`clice index stats --workspace /path/to/project` prints what the persisted index contains. [A Faster First Index](./config-guide.md#a-faster-first-index) says how to make the first one take less time.
