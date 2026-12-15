# Toolchain Changelog

Pitfalls of building clice with xclang's toolchain and libclang under Bazel
(`MODULE.bazel`, `.bazelrc`, `BUILD.bazel`, `bazel/`, CI) that still apply;
`llvm-changelog.md` covers clang API changes. Every entry: what you see, why,
the fix, and how to check it before spending CI time. Add one with every
toolchain change; drop one once nothing can bring it back.

## What xclang owns

xclang's Bazel module carries the ThinLTO cache (clice's `bazel/clice.bazelrc` only
names the directory, `--repo_env=XCLANG_THINLTO_CACHE`), `-oso_prefix` on
macOS (`--keep-icf-stabs` only on the links that make a dSYM), stripping by
object format, the choice of the ASan libclang (`@libclang` follows
`--features=asan`), the Windows system libraries of `@libclang`,
`clang-tidy-config.h`, the resource directory (`xclang_resource_dir`), a
program's GSYM and dSYM (`xclang_debug_symbols`), module interfaces that
embed their sources (`-fmodules-embed-all-files`, which an importer's
sandbox needs) and Apple's SDK for the macOS targets off macOS hosts.
`compile_commands.json` comes from the `compdb` module of the same
registry. Windows builds target MinGW (`*-w64-mingw32`), the one Windows ABI
xclang has. A problem in any of these is fixed in xclang and arrives with a
new release; clice-side workarounds for them do not belong in clice's Bazel
files.

## Bazel and CI

- **Bazel fails during module resolution with
  `syntax error at '<': expected expression` (exit 48).** `bcr.bazel.build`
  serves an HTML redirect page for missing paths, and its CDN intermittently
  returns that page with HTTP 200 when Bazel probes the Central Registry for
  clice-only modules (`cpptrace@*.clice.*`, `xclang`, etc.), so Bazel parses
  the HTML as `MODULE.bazel` Starlark. Putting `bazel.clice.io` first is not an
  option either: GitHub Pages answers hot missing BCR paths with HTTP 503. Fix:
  `bazel/clice.bazelrc` points at the Central Registry's GitHub source
  (`https://raw.githubusercontent.com/bazelbuild/bazel-central-registry/main/`)
  before `https://bazel.clice.io/`, which returns plain HTTP 404 for missing
  paths. Check: `npx bazel mod graph` after removing `MODULE.bazel.lock`
  resolves every module with no `bcr.bazel.build` entry in the regenerated
  lockfile.
- **A build for a macOS target on Linux prints Apple's license terms and
  stops.** Off a macOS host the macOS targets build against Apple's SDK,
  which xclang's module fetches only once the root module accepts its
  license: `MODULE.bazel`'s `xclang.macos_sdk(accept_license = True)`, for
  `tools/modules/modules.ts`, which generates every configuration of `modules/`
  on x64 Linux. CI builds every target on x64 Linux (`build_os` in `test.yml`)
  and tests on the target's runner. Check: `npx bazel build --platforms=@xclang//platforms:aarch64-apple-darwin //modules:demand`
  on x64 Linux.
- **A bazelrc setting for one target OS never reaches the releases.**
  `--enable_platform_specific_config` picks a `common:<os>` line by the
  host, and CI builds every target on Linux: the line
  `common:macos --@mimalloc//:override=true` reached only builds run on a
  Mac, so the macOS releases allocated through libmalloc. A setting that
  depends on the target is a `select()` on its constraints: the registry's
  mimalloc takes malloc over on Linux and macOS alone, and clice sets the
  flag for every target. Check: on Linux, `npx bazel aquery --platforms=@xclang//platforms:aarch64-apple-darwin 'mnemonic("CppCompile", @mimalloc//:mimalloc)'`
  lists `-DMI_MALLOC_OVERRIDE`; `tools/release/system_libraries.ts` fails a
  Linux or macOS package whose malloc is the system's.
- **A huge single allocation on Linux (e.g. a large `constexpr` array)
  faults pages until the OOM killer sends SIGKILL instead of failing up front
  with `ENOMEM`.** Upstream mimalloc passes `MAP_NORESERVE` to every Linux
  `mmap` when `vm.overcommit_memory == 0`, bypassing `__vm_enough_memory()`
  even for direct-OS allocations larger than an arena. The registry's
  `mimalloc 2.5.3.clice.3` keeps `MAP_NORESERVE` for arena reservations and
  `PROT_NONE` mappings alone, and omits it on direct-OS committed allocations
  (`patches/0002-linux-direct-os-alloc-reserve.patch`). Check: `clice-io/bazel`'s
  `packages/mimalloc/test/overcommit_test.c` and `clice inspect` on a 56 GiB
  `constexpr` array under `-fconstexpr-steps=0` failing immediately with
  `clice: out of memory`.
- **A native build on a Mac or Windows stops in analysis: `//bazel:version_cpp`
  matches none of its conditions.** Without `--platforms` the target is the
  host platform, which has only an os and a cpu, and xclang's C library
  constraint takes its default there, glibc off a musl machine: a triple's
  `config_setting` that names `macosx` or `mingw` never matches it. CI
  builds every target on Linux with `--platforms`, whose platforms name
  their C library, so only a build on the Mac or Windows machine itself
  meets it (the ecosystem's clice macOS job runs `@compdb//:refresh` there).
  Fix: `bazel/BUILD.bazel`'s triples name the C library on Linux alone,
  where glibc and musl share the os and cpu. Check:
  `npx bazel cquery //bazel:version_cpp` on a macOS box.
- **Every link of clice takes minutes.** The libclang archives hold ThinLTO
  bitcode; lld redoes its code generation on every link unless its cache has
  it. The cache directory is one path per OS (`.bazelrc`: the path is in the
  links' action keys), under `/var/tmp` on Linux, which the sandbox may
  write (`--sandbox_writable_path`); CI keeps it in the Bazel cache entry.
  Check: after a link `/var/tmp/xclang-thinlto` (`C:/xclang-thinlto`) is
  full, and relinking after an edit takes seconds.
- **Two builds of one commit write different `clice.gsym` files.**
  llvm-gsymutil orders its output by thread scheduling. Fix:
  `--num-threads=1` in `xclang_debug_symbols`' `gsymutil_args`
  (`bazel/defs.bzl`). Check: build `//:gsym` twice without the disk cache
  and compare.
- **Fewer Windows unit tests than the last green main run's Windows jobs, or
  `clice --help` aborting with "The <name> subcommand is not registered".**
  lld's `--gc-sections` drops a COMDAT nothing references, initializer and
  all, and an archive member nothing references is never linked. zest's
  registrations are ordinary variables since kotatsu 0.1.0.226, the
  driver's too, and the `driver` library is `alwayslink`, so both programs
  link with `gc_sections` on every OS. Check: the Windows jobs'
  `N tests from M test suites` line matches the last green main run's
  (Linux runs more: some tests are compiled out on Windows);
  `clice --help` lists every subcommand.
- **Windows: the version is `0.1.0`.** `--workspace_status_command=<script>.sh`
  runs through `cmd.exe`, which hands a `.sh` to its file association and
  reads nothing back. Fix: `bazel/workspace_status.mjs`, run by node on every
  host. Check: `clice --version` on Windows names the commit.
- **macOS: a module unit compiles as if its dependencies' `defines` were
  unset** (spdlog falls back to its bundled fmt, `fmt_lib` names `fmt`).
  rules_cc's macOS feature list left the defines to Bazel's legacy feature,
  whose actions are not the C++20 module compiles and scans; xclang
  23.1.2.8 puts `preprocessor_defines_feature` in the list. Check:
  `npx bazel aquery 'mnemonic("CppCompile", //modules:third_party)'` on macOS lists
  `-DSPDLOG_COMPILED_LIB`.

## musl

- **A musl build takes glibc's settings, or fails to choose.** glibc and
  musl targets share `@platforms//os:linux` and the cpu, so a
  `config_setting` of those two matches both (the version's triple in
  `bazel/BUILD.bazel`), and a `modules/` condition of `__linux__` and the
  cpu holds in both. The C library is `@xclang//platforms/libc:glibc` or
  `:musl` for Bazel; for the preprocessor, which no macro tells,
  `__has_include(<gnu/libc-version.h>)` (`tools/modules/modules.ts`).
  Check: a musl build's crash report, which `tools/release/crash_symbols.ts`
  makes, names a `-linux-musl` target.
- **A library fails to compile for musl only.** A package that names a
  glibc function for every Linux target, as the registry's cpptrace did
  `dladdr1` until `1.0.4.clice.3`, builds everywhere CI ran before the musl
  targets; a `modules/` export that musl defines as a macro needs the
  `#undef` `clice modularize` writes (`#define stdout (stdout)`). Check:
  `pixi run build RelWithDebInfo -- --platforms=@xclang//platforms:x86_64-unknown-linux-musl --keep_going`
  lists every such failure at once.

## macOS

- **The dSYM, hence the GSYM, has no line information for half of clice's
  sources** (`crash_handler` symbolizes without `logging.cpp`). A partition
  `foo.cppm` and its implementation unit `foo.cpp` both compile to `foo.o`
  in one archive; the debug map names archive members by name, and dsymutil
  takes the first. xclang 23.1.2.9 has `supports_start_end_lib` on Linux and
  macOS, so Bazel links the objects themselves. Check:
  `llvm-nm -ap bin/clice | grep ' OSO ' | grep -c '\.a('` prints 0.
- **`clice.gsym` names functions but no lines, or the debugger finds no
  debug info.** Mach-O programs keep their DWARF in the object files,
  recorded by absolute path; xclang's `-oso_prefix` makes the paths relative
  to the execution root, and its `generate_dsym_file` feature links the dSYM
  `xclang_debug_symbols` converts. Check: `dsymutil -s build/RelWithDebInfo/bin/bin/clice | grep OSO`
  names `bazel-out/...`; `tools/release/symbolize.ts` on a macOS crash log prints
  `file:line` for clice's frames.
- **The binary links the SDK's `libc++.dylib`.** `--no-default-config`
  (conda-forge's clang habit) drops xclang's config files, which select its
  static, hermetic libc++ (hidden visibility, libc++abi merged in). Never
  pass it. The SDK's `libc++.1.dylib` still arrives through system frameworks
  (libuv → CoreFoundation → libobjc); two libc++ in one process is expected.
  Check: `tools/release/system_libraries.ts` (CI runs it on every platform that packages).

## Windows

- **MSVC's headers are not found unless `VCToolsInstallDir` is set or
  `cl.exe` is in `PATH`** (#714); the include paths name Visual Studio
  2010–2005. LLVM builds its Visual Studio Setup API lookup (`MSVCPaths.cpp`)
  only with MSVC, and xclang's Windows libclang is MinGW-built. xclang's
  `patches/0004` builds it on MinGW until llvm/llvm-project#226794 lands.
  Check: xclang's Windows smoke test, `clang++ --target=<arch>-pc-windows-msvc -###`
  naming `VC\Tools\MSVC\` with no Visual Studio environment.
- **`pixi run` hangs for minutes on the Windows checkout.** A `pixi install`
  in progress holds the environment lock: wait or stop it
  (`tasklist | findstr pixi`).

## libclang and the driver

- **The toolchain query finds no clang job in the driver's `-v` output.**
  xclang's tools are one multi-call `llvm` binary: the job reads
  `"…/bin/llvm" "clang" "-cc1" …`, and `parse_clang_job` skips the tool
  name before `-cc1`. Check: `ClangTests.ClangJobMultiCall`.
- **A `g++` command, queried through the in-process driver, gets libc++'s
  headers** (no `<print>`). xclang 23.1.2.1 built clang with
  `CLANG_DEFAULT_CXX_STDLIB=libc++` (and the runtime and linker defaults),
  and libclang's driver shares them; since 23.1.2.2 they are upstream's and
  xclang's config files choose its runtimes. Check: `clang++ --no-default-config -### x.o`
  of the xclang in use links `-lstdc++`.
- **The master or a worker crashes on a log line with a string of 256 bytes,
  or a multiple of it** (a file path of exactly 256 bytes). libc++'s
  `format_to` into a container writes past its 256-code-unit stack buffer
  after such an argument (llvm/llvm-project#154670), and spdlog's
  `std::format` back end goes through it. xclang's `patches/0006` until
  llvm/llvm-project#226791 lands. Check: xclang's smoke test formats 256 `a`
  and a literal into a string under ASan.
- **Completion or signature help on a constructor call inside a class
  template crashes a worker** (#701): a clang 19 regression in the partial
  ordering of the class's constructor templates when its pack follows
  another parameter (llvm/llvm-project#226788). xclang's `patches/0001`.
  Check: `ConstructorTemplatesAnswered` in
  `unittests/worker/stateless_tests.cpp`.
- **Any CDB entry with `-fsanitize=address` (or another sanitizer with a
  default ignorelist) kills the worker**:
  `LLVM ERROR: can't open file .../lib/clang/<major>/share/asan_ignorelist.txt`,
  signal 6. The driver emits
  `-fsanitize-system-ignorelist=<its resource dir>/share/...` after checking
  the file exists in its own tree, and cc1 opens ignorelists with
  `createOrDie`; clice's resource directory ships `include/` alone. clice
  rewrites only the resource dir itself and `include/` under it; every other
  path the driver derived from its resource dir stays external
  (`src/command/toolchain.cpp`). Check: `ToolchainTests.ResourceDirBecomesOurs`, the
  case `tests/compile/flags/03_sanitizers`.
- **Include completion lists `vaesintrin.h` among the headers code
  includes, or another compiler's copy of a builtin header clang gained
  stays visible.** clice knows the builtin headers of its resource
  directory from `builtin_headers.inc`, which the `builtin_headers_inc`
  genrule (`BUILD.bazel`) writes from `:resource_dir` at build time,
  marking Internal the ones that say "Never use <x> directly". A release
  that moves them out of `lib/clang/<major>/include/`, or words that error
  otherwise, empties the table or its Internal entries. Check:
  `bazel-bin/builtin_headers.inc` lists `stddef.h` as Public and
  `avxintrin.h` as Internal; `CompleteIncludePath.InternalBuiltinsLast`.
- **A clang assertion aborts a Debug run** (`Qualifier must be dependent`,
  say) where RelWithDebInfo passes. Only the ASan libclang has assertions on:
  the abort is a clice bug the release build swallows. Fix clice; never turn
  the assertions off.
- **lldb says `member access into incomplete type 'clang::TypedefNameDecl'`
  in a clice frame.** `-fno-standalone-debug` (the default) emits a class's
  definition next to its vtable, inside the libclang archives, which carry
  line tables only. Stack traces still resolve; for an interactive session
  build with `--copt=-fstandalone-debug`. Check:
  `expr decl->getNameAsString()` in a clice frame.
