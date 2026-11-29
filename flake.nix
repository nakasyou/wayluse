{
  description = "Wayluse CLI for Wayland desktops";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs, ... }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
    in
    {
      packages = nixpkgs.lib.genAttrs systems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          inherit (pkgs.lib) fileset;
          manifest = builtins.fromTOML (builtins.readFile ./packages/wayluse/Cargo.toml);
        in
        rec {
          wayluse = pkgs.rustPlatform.buildRustPackage {
            pname = "wayluse";
            inherit (manifest.package) version;

            src = fileset.toSource {
              root = ./.;
              fileset = fileset.unions [
                ./packages/wayluse/Cargo.toml
                ./packages/wayluse/Cargo.lock
                ./packages/wayluse/src
                ./packages/wayluse-daemon/Cargo.toml
                ./packages/wayluse-daemon/build.rs
                ./packages/wayluse-daemon/src
                ./packages/wayluse-mcp/Cargo.toml
                ./packages/wayluse-mcp/src
                ./packages/browser-extension-client/Cargo.toml
                ./packages/browser-extension-client/src
                (fileset.fileFilter (file: file.hasExt "c" || file.hasExt "h") ./packages/wayland-use)
                (fileset.fileFilter (file: file.hasExt "c" || file.hasExt "h") ./packages/at-spi)
              ];
            };
            sourceRoot = "source/packages/wayluse";
            cargoLock.lockFile = ./packages/wayluse/Cargo.lock;
            meta.mainProgram = "wayluse";
          };

          default = wayluse;
        });

      apps = nixpkgs.lib.genAttrs systems (system: {
        default = {
          type = "app";
          program = "${nixpkgs.lib.getExe self.packages.${system}.default}";
        };
      });
    };
}
