{ pkgs, clice }:
let
  inherit (pkgs) lib;
  compilers = [
    (pkgs.callPackage ./test-toolchain.nix { inherit (clice) deps; })
    pkgs.gcc
  ];
  source = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../package.json
      ../package-lock.json
      ../.npmrc
      ../tools
      ../tests
      ../ecosystem/package.json
      ../editors/vscode/package.json
    ];
  };
in
{
  unit =
    pkgs.runCommand "clice-unit-tests"
      {
        nativeBuildInputs = compilers;
      }
      ''
        ${clice.test}/bin/unittests --verbose --jobs 1
        touch "$out"
      '';

  cases = pkgs.stdenvNoCC.mkDerivation {
    name = "clice-cases";
    src = source;
    nativeBuildInputs = compilers ++ [
      pkgs.nodejs_24
      pkgs.npmHooks.npmConfigHook
      pkgs.autoPatchelfHook
      pkgs.llvmPackages_23.clang-tools
      pkgs.cmake
      pkgs.ninja
      pkgs.git
    ];
    buildInputs = [ pkgs.stdenv.cc.cc.lib ];
    npmDeps = pkgs.fetchNpmDeps {
      src = source;
      hash = (import ./dependencies.nix).npm;
    };
    npmFlags = [ "--ignore-scripts" ];
    dontConfigure = true;
    CLICE_EXECUTABLE = lib.getExe clice;
    CLICE_CASES_SHARD = "1/1";
    CI = true;
    buildPhase = ''
      runHook preBuild
      autoPatchelf node_modules
      npm run cases --workspace tests
      runHook postBuild
    '';
    installPhase = ''
      touch "$out"
    '';
  };
}
