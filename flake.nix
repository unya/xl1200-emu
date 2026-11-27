{
  description = "Symbolics Ivory / XL1200 hardware emulator and reverse-engineering toolkit";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = import nixpkgs { inherit system; };
        lib = pkgs.lib;

        # Scope emulator sources strictly to ./emu so Nix never hashes >10 GiB
        # of disk images or Genera media into /nix/store.
        emuSrc = lib.fileset.toSource {
          root = ./.;
          fileset = ./emu;
        };

        mingwPkgs = pkgs.pkgsCross.mingwW64;

        # nixpkgs-unstable cross-compilation fixes for MinGW-w64 glib, libslirp & sdl3
        glibWin = (mingwPkgs.glib.override {
          python3 = pkgs.python3;
          python3Packages = pkgs.python3Packages;
          libsysprof-capture = null;
          withIntrospection = false;
        }).overrideAttrs (old: {
          outputs = [ "bin" "out" "dev" ];
          mesonFlags = (old.mesonFlags or [ ]) ++ [
            "-Dsysprof=disabled"
            "-Dtests=false"
            "-Ddocumentation=false"
          ];
          doCheck = false;
          postFixup = "";
        });

        slirpWin = (mingwPkgs.libslirp.override {
          glib = glibWin;
        }).overrideAttrs (old: {
          separateDebugInfo = false;
          meta = old.meta // { platforms = lib.platforms.all; };
        });

        sdl3Win = (mingwPkgs.sdl3.override {
          vulkanSupport = false;
        }).overrideAttrs {
          doCheck = false;
        };

        winPkgConfigPath = lib.concatStringsSep ":" (
          map (p: "${lib.getDev p}/lib/pkgconfig:${lib.getLib p}/lib/pkgconfig") [
            sdl3Win
            slirpWin
            glibWin
          ]
        );

        winDllSearchPath = lib.concatStringsSep ":" (
          map (p: "${lib.getBin p}/bin:${lib.getLib p}/lib:${lib.getLib p}/x86_64-w64-mingw32/lib") ([
            sdl3Win
            slirpWin
            glibWin
            mingwPkgs.windows.pthreads
            mingwPkgs.stdenv.cc.cc
            mingwPkgs.pcre2
            mingwPkgs.libiconv
            mingwPkgs.gettext
            mingwPkgs.zlib
            mingwPkgs.libffi
          ] ++ lib.optional (mingwPkgs.windows ? mcfgthreads) mingwPkgs.windows.mcfgthreads)
        );

        defaultDevPackages = with pkgs; [
          pkg-config
          sdl3
          libslirp
          glib
          xorg-server # provides Xephyr
          poke # GNU Poke for .pk pickle analysis
          curl # scripts/fetch-assets.sh
          hfsutils # MacIvory HFS image extraction (fetch-assets.sh --macivory)
          poppler-utils # pdftotext (fetch-assets.sh --extract-text)
        ];
      in
      {
        packages = {
          default = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200";
            version = "0.1.0";
            src = emuSrc;

            nativeBuildInputs = [ pkgs.pkg-config ];
            buildInputs = [
              pkgs.sdl3
              pkgs.libslirp
              pkgs.glib
            ];

            buildPhase = ''
              runHook preBuild
              make -C emu CORE_OPT_FLAGS="-O3 -funroll-loops" all
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              mkdir -p "$out/bin" "$out/share/ivory-xl1200"
              cp emu/build/ivory-xl1200 emu/build/libivory_core.so emu/build/ivory-fep-convert "$out/bin/"
              cp emu/xl1200.scm.example "$out/share/ivory-xl1200/"
              runHook postInstall
            '';
          };

          windows = mingwPkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-windows";
            version = "0.1.0";
            src = emuSrc;

            nativeBuildInputs = [
              pkgs.pkg-config
              mingwPkgs.buildPackages.binutils
            ];
            buildInputs = [
              sdl3Win
              slirpWin
              glibWin
              mingwPkgs.windows.pthreads
            ];

            WIN_PKG_CONFIG_PATH = winPkgConfigPath;
            WIN_DLL_SEARCH_PATH = winDllSearchPath;

            buildPhase = ''
              runHook preBuild
              make -C emu TARGET_OS=windows dist-win
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              mkdir -p "$out/bin"
              cp -r emu/build-win/dist/* "$out/bin/"
              runHook postInstall
            '';
          };
        };

        devShells = {
          default = pkgs.mkShell {
            packages = defaultDevPackages;
          };

          mingw = pkgs.mkShell {
            packages = defaultDevPackages
              ++ [
                mingwPkgs.stdenv.cc
                mingwPkgs.buildPackages.binutils
              ]
              ++ lib.optionals pkgs.stdenv.hostPlatform.isLinux [
                pkgs.wineWow64Packages.minimal
              ];

            WIN_PKG_CONFIG_PATH = winPkgConfigPath;
            WIN_DLL_SEARCH_PATH = winDllSearchPath;
          };
        };
      });
}
