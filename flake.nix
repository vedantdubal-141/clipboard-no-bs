{
  description = "clipboard-no-bs - lightweight clipboard history for X11 and Wayland";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      forAllSystems = nixpkgs.lib.genAttrs [
        "x86_64-linux"
        "aarch64-linux"
      ];

      ravenRev = "290d2e8bbc383ad5d575b175cbaa11ab84753b97"; # Raven v0.3.1
    in
    {
      packages = forAllSystems (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          clipboard-no-bs = pkgs.stdenv.mkDerivation {
            pname = "clipboard-no-bs";
            version = "0.0.1";
            src = ./.;

            nativeBuildInputs = with pkgs; [
              pkg-config
              cmake
              ninja
            ];
            buildInputs = with pkgs; [
              wayland
              libxcb
              libx11
              vulkan-loader
              vulkan-headers
            ];

            # Raven is built from source (the release tarball's vendored SDK
            # is glibc-only). Replace the fakeHash with the real one reported
            # by a first `nix build` attempt.
            configurePhase = ''
              runHook preConfigure
              raven_src=${pkgs.fetchFromGitHub {
                owner = "oscar-soirey";
                repo = "Raven";
                rev = ravenRev;
                hash = pkgs.lib.fakeHash;
              }}
              cmake -S "$raven_src" -B raven-build -G Ninja \
                -DCMAKE_BUILD_TYPE=Release \
                -DRAVEN_FETCH_VULKAN_HEADERS=OFF \
                -DRAVEN_BUILD_EXAMPLES=OFF \
                -DRAVEN_BUILD_TESTS=OFF \
                -DRAVEN_BUILD_TOOLS=OFF \
                -DRAVEN_BUILD_WEB=OFF
              cmake --build raven-build
              cmake --install raven-build --prefix raven-install
              mkdir -p raven-sdk/gnu-static
              cp -a raven-install/include raven-sdk/gnu-static/
              cp -a raven-install/lib raven-sdk/gnu-static/
              runHook postConfigure
            '';

            buildPhase = ''
              runHook preBuild
              make -j$NIX_BUILD_CORES
              make -C ui RAVEN_STATIC=1 -j$NIX_BUILD_CORES
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              make install PREFIX=$out DESTDIR=
              make -C ui RAVEN_STATIC=1 install PREFIX=$out DESTDIR=
              runHook postInstall
            '';

            meta = {
              description = "Lightweight clipboard history manager for X11 and Wayland";
              homepage = "https://github.com/vedantdubal-141/clipboard-no-bs";
              license = pkgs.lib.licenses.agpl3Plus;
              platforms = pkgs.lib.platforms.linux;
            };
          };
          default = self.packages.${system}.clipboard-no-bs;
        }
      );
    };
}
