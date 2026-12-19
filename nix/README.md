# Nix packaging

The root flake exports `packages.<system>.clice` (also `default`),
`checks.<system>.unit`, `checks.<system>.cases`, and `overlays.default` for
`x86_64-linux` and `aarch64-linux`.

```shell
nix build
nix run . -- --version
nix flake check
nix fmt
```

`package.nix` builds the same `//:dist` target as `pixi run build`, using
nixpkgs' Bazel 9. `MODULE.bazel` selects xclang and the libraries. Nix fetches
the configured Bazel dependencies into a fixed-output cache, then compiles
offline. The host toolchain's executables are patched for Nix after fetching;
its target sysroots are preserved.

The first build downloads several gigabytes of dependencies and compiles
both clice and its unit-test executable. The dependency cache is named by
the contents of `MODULE.bazel`, so unchanged dependencies are shared across
clice revisions.

The base version comes from `bazel/workspace_status.mjs`. Git inputs append
`+g<short-revision>` (and `-dirty` for local changes), including at tagged
revisions; source archives without Git metadata use the base version alone.
Git checkouts include only tracked files: run `git add` for new files before
building them with Nix.

The executable defaults `NIX_CC_USE_RESPONSE_FILE` to `0`: nixpkgs' compiler
wrapper otherwise misquotes non-ASCII paths in the `C` locale used for
compiler queries.

The `out` output holds clice and its Clang resource directory. The `test`
output holds the unit-test executable. `checks.nix` runs the existing unit
and case suites with the build's xclang toolchain, with the case runner's
npm workspace installed offline from `package-lock.json`. Pixi's task
definitions remain in `pixi.toml`; the build targets and test runners are shared.
GCC and clang-format come from the locked nixpkgs and can differ from Pixi's
pins; run both checks after updating that lock.

## Updating dependencies

`dependencies.nix` records the Bazel dependency cache hash for each Bazel
version and architecture, and the npm cache hash. A Bazel or module update
can change the former; a `package-lock.json` update changes the latter.
Add an entry for a new Bazel version before refreshing its hashes.

To refresh a hash, temporarily set its entry to
`sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=`, then build the cache
on the corresponding architecture:

```shell
nix build .#packages.aarch64-linux.clice.deps --no-link
nix build .#checks.aarch64-linux.cases.npmDeps --no-link
```

Replace the entry with the hash Nix reports as `got`, then run `nix build`
and `nix flake check`. Refresh the Bazel cache on `x86_64-linux` too.
Updates to the nixpkgs input can also change the cache layout or Bazel
version and require new hashes.

`registries.nix` pins the Bazel Central Registry and clice's registry so
module resolution also works offline. When adding a module version, update
the corresponding registry's commit and hash before refreshing the Bazel
dependency caches.

`package.nix` substitutes the registry URLs and the ThinLTO sandbox setting
in `bazel/clice.bazelrc`; changes to those settings must update the
substitutions too. After changes to the fetch recipe, use
`nix build .#packages.aarch64-linux.clice.deps --no-link --rebuild` to verify
the recorded hash even if the cache already exists.

## Using another package set

A consumer can keep clice's nixpkgs pin independent of its own. To share
the consumer's package set, use
`inputs.clice.inputs.nixpkgs.follows = "nixpkgs"` or apply
`overlays.default`.

The dependency archive embeds the exact Bazel name and is produced by
nixpkgs' `buildBazelPackage`. A different Bazel version needs a matching
hash; changes to the helper can require one even with the same Bazel
version. An unknown Bazel version fails evaluation with instructions to
override the hash.

For an overlay package, start with a placeholder hash:

```nix
pkgs.clice.override {
  bazelDependenciesHash = pkgs.lib.fakeHash;
}
```

Build that package and replace the placeholder with the hash Nix reports
as `got`. For `follows`, apply the same override to
`clice.packages.${system}.clice`. The `bazel_9` argument can also be
overridden to select another compatible Bazel 9.

The package can also be called directly with `pkgs.callPackage
./nix/package.nix { }`, with the same arguments.
