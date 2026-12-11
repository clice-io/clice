{
  description = "clice — a C/C++ language server";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = nixpkgs.lib.genAttrs systems;
      revision = nixpkgs.lib.removeSuffix "-dirty" (self.rev or self.dirtyRev or "");
      baseVersion = builtins.head (
        builtins.match ".*const BASE_VERSION = \"([^\"]+)\";.*" (
          builtins.readFile ./bazel/workspace_status.mjs
        )
      );
      shortRevision = self.shortRev or self.dirtyShortRev or "";
      version = baseVersion + nixpkgs.lib.optionalString (shortRevision != "") "+g${shortRevision}";
      package = pkgs: pkgs.callPackage ./nix/package.nix { inherit version revision; };
    in
    {
      packages = forAllSystems (
        system:
        let
          clice = package nixpkgs.legacyPackages.${system};
        in
        {
          inherit clice;
          default = clice;
        }
      );

      overlays.default = final: prev: { clice = package final; };

      checks = forAllSystems (
        system:
        import ./nix/checks.nix {
          pkgs = nixpkgs.legacyPackages.${system};
          clice = self.packages.${system}.clice;
        }
      );

      formatter = forAllSystems (system: nixpkgs.legacyPackages.${system}.nixfmt-tree);
    };
}
