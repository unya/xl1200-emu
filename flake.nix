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

        siteSrc = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.difference
            (lib.fileset.unions [
              ./docs
              ./site
              ./scripts/assets.tsv
              ./README.md
              ./LICENSE
              ./THIRD_PARTY_NOTICES.md
            ])
            (lib.fileset.unions [
              (lib.fileset.maybeMissing ./docs/reference/macivory)
              (lib.fileset.maybeMissing ./docs/reference/extracted)
            ]);
        };

        defaultDevPackages = with pkgs; [
          pkg-config
          sdl3
          libslirp
          glib
          zip
          patchelf
          makeself
          hugo
          xorg-server # provides Xephyr
          poke # GNU Poke for .pk pickle analysis
          sbcl # Primary ANSI Common Lisp runtime for tools/ivasm/
          ecl # ANSI CL portability gate for tools/ivasm/
          clisp # Strict ANSI CL portability gate for tools/ivasm/
          curl # scripts/fetch-assets.sh
          hfsutils # MacIvory HFS image extraction (fetch-assets.sh --macivory)
          poppler-utils # pdftotext (fetch-assets.sh --extract-text)
        ];
      in
      {
        packages = {
          default = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200";
            version = "0.9.0";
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
            version = "0.9.0";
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

          linux-bundle = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-linux-bundle";
            version = "0.9.0";
            dontUnpack = true;
            dontStrip = true;
            dontPatchELF = true;

            nativeBuildInputs = [
              pkgs.patchelf
              pkgs.makeself
              pkgs.gnutar
              pkgs.gzip
            ];

            buildPhase = ''
              runHook preBuild
              stage="$PWD/ivory-xl1200-linux-x86_64"
              mkdir -p "$stage/bin" "$stage/lib"

              cp "${self.packages.${system}.default}/bin/ivory-xl1200" "$stage/bin/"
              cp "${self.packages.${system}.default}/bin/libivory_core.so" "$stage/bin/"
              cp "${self.packages.${system}.default}/bin/ivory-fep-convert" "$stage/bin/"
              cp "${self.packages.${system}.default}/share/ivory-xl1200/xl1200.scm.example" "$stage/"
              chmod u+w "$stage/bin/"*

              # Collect runtime shared library closure + Nix ld-linux dynamic loader
              collect_deps() {
                ldd "$1" 2>/dev/null | awk '
                  /=> \// { print $3 }
                  /^\t\// { print $1 }
                ' | sort -u
              }

              {
                collect_deps "$stage/bin/ivory-xl1200"
                collect_deps "$stage/bin/libivory_core.so"
                collect_deps "$stage/bin/ivory-fep-convert"
              } | sort -u > deps.txt

              while IFS= read -r libpath; do
                [ -f "$libpath" ] || continue
                base="$(basename "$libpath")"
                if [ ! -e "$stage/lib/$base" ]; then
                  cp -L "$libpath" "$stage/lib/$base"
                  chmod u+w "$stage/lib/$base"
                fi
              done < deps.txt

              # Ensure canonical ld-linux-x86-64.so.2 name exists in lib/
              ldso="$(find "$stage/lib" -maxdepth 1 -name 'ld-linux*.so.*' | head -n 1)"
              if [ -z "$ldso" ]; then
                echo "error: ld-linux loader not found in ldd closure" >&2
                exit 1
              fi
              ldname="$(basename "$ldso")"

              # Rewrite RPATH on bundled binaries & libs (never patchelf ld-linux itself)
              patchelf --set-rpath '$ORIGIN/../lib:$ORIGIN' "$stage/bin/ivory-xl1200"
              patchelf --set-rpath '$ORIGIN/../lib:$ORIGIN' "$stage/bin/libivory_core.so"
              patchelf --set-rpath '$ORIGIN/../lib:$ORIGIN' "$stage/bin/ivory-fep-convert"
              for so in "$stage/lib/"*.so*; do
                [ -f "$so" ] || continue
                case "$(basename "$so")" in
                  ld-linux*) continue ;;
                esac
                patchelf --set-rpath '$ORIGIN' "$so" 2>/dev/null || true
              done

              cat > "$stage/ivory-xl1200" <<EOF
              #!/usr/bin/env sh
              set -eu
              HERE="\$(CDPATH= cd -- "\$(dirname -- "\$0")" && pwd)"
              # Preserve hot-reloadable libivory_core.so beside the bundled binary
              export IVORY_CORE_SO="''${IVORY_CORE_SO:-\$HERE/bin/libivory_core.so}"
              exec "\$HERE/lib/$ldname" --library-path "\$HERE/lib" "\$HERE/bin/ivory-xl1200" "\$@"
              EOF
              chmod +x "$stage/ivory-xl1200"

              cat > "$stage/ivory-fep-convert" <<EOF
              #!/usr/bin/env sh
              set -eu
              HERE="\$(CDPATH= cd -- "\$(dirname -- "\$0")" && pwd)"
              exec "\$HERE/lib/$ldname" --library-path "\$HERE/lib" "\$HERE/bin/ivory-fep-convert" "\$@"
              EOF
              chmod +x "$stage/ivory-fep-convert"

              cat > "$stage/README-LINUX-BUNDLE.txt" <<'EOF'
              Ivory XL1200 Emulator — Self-Contained Linux x86_64 Bundle
              ==========================================================
              Run:
                ./ivory-xl1200 --config xl1200.scm.example
                ./ivory-fep-convert --help

              Notes:
              - This bundle carries its own dynamic loader, SDL3, libslirp, and glib
                so it does not depend on host glibc or Nix.
              - If host OpenGL/EGL drivers conflict with the bundled glibc, ivory-xl1200
                automatically falls back from Wayland to X11/XWayland + software rendering;
                you can also force it explicitly with:
                  SDL_VIDEODRIVER=x11 SDL_RENDER_DRIVER=software ./ivory-xl1200 ...
              - No Symbolics Boot PROMs, worlds, or disk images are included.
              EOF

              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              mkdir -p "$out"
              tar -C "$PWD" -czf "$out/ivory-xl1200-linux-x86_64.tar.gz" ivory-xl1200-linux-x86_64
              makeself --gzip --quiet "$PWD/ivory-xl1200-linux-x86_64" \
                "$out/ivory-xl1200-linux-x86_64.run" \
                "Ivory XL1200 Emulator (Linux x86_64)" \
                ./ivory-xl1200
              runHook postInstall
            '';
          };

          site = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-site";
            version = "0.9.0";
            src = siteSrc;

            nativeBuildInputs = [ pkgs.hugo ];

            buildPhase = ''
              runHook preBuild
              hugo --noBuildLock --source site --destination "$PWD/_site" --minify
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              cp -r "$PWD/_site" "$out"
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
