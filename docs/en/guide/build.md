# Build from Source

clice builds with [Bazel](https://bazel.build) alone. Bazel downloads everything the build uses: the C++ toolchain and the prebuilt LLVM/Clang libraries of one [xclang](https://github.com/clice-io/xclang) release, clice-io's clang toolchain, and the other libraries clice links. The repository's pixi and npm set up the tools the tests and the docs need; building clice needs neither.

## With Nix

On `x86_64-linux` and `aarch64-linux`, with flakes enabled, build the current checkout:

```shell
nix build
./result/bin/clice --version
nix flake check
```

Nix provides Bazel and fetches its dependencies into a hash-verified cache before compiling in the offline sandbox. clice is built from the checkout's source with the pinned xclang compiler and prebuilt LLVM/Clang libraries. The result includes the Clang resource directory alongside the executable.

Git checkouts include only tracked files: run `git add` for new files before building them with Nix. The base version comes from `bazel/workspace_status.mjs`; Git inputs append a commit identifier, even at tagged revisions, while source archives without Git metadata use the base version alone.

The flake's package definition and dependency hashes live under `nix/`; [Nix packaging](https://github.com/clice-io/clice/blob/main/nix/README.md) describes updating them. `nix flake check` runs the existing unit and case suites. Pixi's development, testing and documentation tasks are defined in `pixi.toml`.

## Requirements

- Bazel, run through [bazelisk](https://github.com/bazelbuild/bazelisk), which fetches the release `.bazelversion` names.
- git on `PATH` (optional): the build reads the base version from `VERSION` and stamps development builds with the commit date and hash from git (or from `git archive` metadata in source tarballs).
- On Windows, Bash (which [Git for Windows](https://gitforwindows.org) includes) and a short Bazel output root, as Bazel's default one is too deep for Windows paths. Put it in `%USERPROFILE%\.bazelrc`:

  ```
  startup --output_user_root=C:/b
  ```

## Building

```shell
bazel build //:bin/clice
```

clice is `build/RelWithDebInfo/bin/bin/clice`, beside the resource directory it reads clang's headers from, `build/RelWithDebInfo/bin/lib/clang`.

The build types are configurations, each with a directory of its own, `build/<type>`:

| Configuration             | Effect                                                                             |
| ------------------------- | ---------------------------------------------------------------------------------- |
| `--config=RelWithDebInfo` | The default: optimized, with debug info                                            |
| `--config=Debug`          | Light optimization (`-O1`) with Address Sanitizer, on x86_64 Linux and arm64 macOS |

`--platforms=@xclang//platforms:<triple>` builds for another target: x86_64 Linux builds every other one, for example `--platforms=@xclang//platforms:aarch64-apple-darwin`.

The LLVM/Clang libraries hold ThinLTO bitcode, so every link of a program redoes their code generation, minutes per program. lld keeps what it generated in a cache, `/var/tmp/xclang-thinlto` (`C:/xclang-thinlto` on Windows), and later links take seconds.

`bazel build //:package //:symbols` builds the release archive and the symbol package, whose `clice.gsym` `tools/release/symbolize.ts` reads: `clice.tar.gz` and `clice-symbol.tar.xz` in `build/<type>/bin` (`.zip` on Windows).

## Working on clice

`bazel run @compdb//:refresh -- --output_groups=+compilation_prerequisites_INTERNAL_` writes a `compile_commands.json` of clice's own sources to the repository root, for clice to work on its own code; the output group builds the generated headers the commands read.

The tests need the tools pixi installs. `bazel build //:dist` builds clice with the unit tests, then `pixi run test` runs the unit tests and the cases (`--config=Debug` and `pixi run test Debug` for the Debug build); [`tests/README.md`](https://github.com/clice-io/clice/blob/main/tests/README.md) says how a case is written.

## Another LLVM Build

clice links the LLVM/Clang libraries of the exact version it is written for, not the system's. A build of one's own replaces the release's with `--repo_env=XCLANG_LIBCLANG_ROOT=<directory>` (`XCLANG_LIBCLANG_ASAN_ROOT` for the ASan one); it has to be built the way xclang builds it, by xclang's `scripts/toolchain.ts`.
