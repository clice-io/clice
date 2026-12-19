{
  lib,
  stdenv,
  buildBazelPackage,
  fetchFromGitHub,
  bazel_9,
  bazelDependenciesHash ?
    (import ./dependencies.nix).bazel.${bazel_9.version}.${stdenv.hostPlatform.system}
      or (throw "clice: no dependency hash for ${bazel_9.name} on ${stdenv.hostPlatform.system}; override bazelDependenciesHash for this package set (see nix/README.md)"),
  autoPatchelfHook,
  makeBinaryWrapper,
  writeShellScript,
  version ? "unstable",
  revision ? "",
}:
let
  system = stdenv.hostPlatform.system;
  registries = import ./registries.nix { inherit fetchFromGitHub; };
  triple =
    {
      x86_64-linux = "x86_64-unknown-linux-gnu";
      aarch64-linux = "aarch64-unknown-linux-gnu";
    }
    .${system};
  status = writeShellScript "clice-workspace-status" ''
    echo ${lib.escapeShellArg "STABLE_CLICE_VERSION ${version}"}
    echo ${lib.escapeShellArg "STABLE_CLICE_COMMIT ${revision}"}
  '';
in
buildBazelPackage {
  name = "clice-bazel-${builtins.substring 0 12 (builtins.hashFile "sha256" ../MODULE.bazel)}";
  pname = "clice";
  inherit version;

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../.bazelrc
      ../.bazelversion
      ../BUILD.bazel
      ../MODULE.bazel
      ../REPO.bazel
      ../bazel
      ../modules
      ../src
      ../unittests
      ../docs/clice.toml
      ../LICENSE
    ];
  };

  bazel = bazel_9;
  USE_BAZEL_VERSION = bazel_9.version;
  dontAddBazelOpts = true;
  bazelTargets = [ "//:dist" ];
  bazelFlags = [
    "--config=RelWithDebInfo"
    "--platforms=@xclang//platforms:${triple}"
    "--workspace_status_command=${status}"
    "--repo_env=XCLANG_THINLTO_CACHE="
  ];

  postPatch = ''
    substituteInPlace bazel/clice.bazelrc \
      --replace-fail "https://bcr.bazel.build/" "file://${registries.central}/" \
      --replace-fail "https://bazel.clice.io/" "file://${registries.clice}/" \
      --replace-fail "common:linux --sandbox_writable_path=/var/tmp/xclang-thinlto" ""
  '';

  fetchAttrs = {
    hash = bazelDependenciesHash;
  };

  buildAttrs = {
    name = "clice-${version}";
    outputs = [
      "out"
      "test"
    ];
    nativeBuildInputs = [
      autoPatchelfHook
      makeBinaryWrapper
    ];
    buildInputs = [ stdenv.cc.libc ];

    preBuild = ''
      bazelFlagsArray+=( "--linkopt=-Wl,--threads=$NIX_BUILD_CORES" )
      for scanner in "$bazelUserRoot/vendor_dir"/*/scan_deps.sh; do
        autoPatchelf "$(dirname "$scanner")/bin"
        patchShebangs "$scanner"
      done
    '';

    installPhase = ''
      runHook preInstall
      mkdir -p "$out/bin" "$out/lib" "$out/share/licenses/clice" "$out/share/examples/clice"
      cp build/RelWithDebInfo/bin/bin/clice "$out/bin/"
      cp -RL build/RelWithDebInfo/bin/lib/clang "$out/lib/"
      cp LICENSE "$out/share/licenses/clice/"
      cp docs/clice.toml "$out/share/examples/clice/"
      mkdir -p "$test/bin"
      cp build/RelWithDebInfo/bin/bin/unittests "$test/bin/"
      ln -s "$out/bin/clice" "$test/bin/clice"
      ln -s "$out/lib" "$test/lib"
      runHook postInstall
    '';

    postFixup = ''
      # cc-wrapper's Bash %q misquotes UTF-8 paths under the C locale used for compiler queries.
      wrapProgram "$out/bin/clice" --set-default NIX_CC_USE_RESPONSE_FILE 0
    '';
  };

  meta = {
    description = "C/C++ language server for modern C++";
    homepage = "https://github.com/clice-io/clice";
    license = lib.licenses.asl20;
    mainProgram = "clice";
    platforms = [
      "x86_64-linux"
      "aarch64-linux"
    ];
  };
}
