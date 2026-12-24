{
  description = "Symbolics Ivory / XL1200 hardware emulator and reverse-engineering toolkit";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = import nixpkgs { inherit system; };
        lib = pkgs.lib;
        version = lib.strings.trim (builtins.readFile ./VERSION);

        # Scope emulator sources strictly to ./emu so Nix never hashes >10 GiB
        # of disk images or Genera media into /nix/store.
        emuSrc = lib.fileset.toSource {
          root = ./.;
          fileset = ./emu;
        };

        promSrc = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.difference
            (lib.fileset.unions [
              ./prom
              ./tools/ivasm
            ])
            (lib.fileset.maybeMissing ./prom/build);
        };

        releaseExtrasSrc = lib.fileset.toSource {
          root = ./.;
          fileset = lib.fileset.unions [
            ./scripts/stage-release-extras.sh
            ./scripts/genera-autoinstall.scm
            ./scripts/run-genera-autoinstall.sh
            ./scripts/build-xl1200-patch-tape.sh
            ./scripts/xl1200-ctl.py
            ./scripts/xl1200-mcp.py
            ./emu/xl1200.scm.example
            ./lisp/xl1200-emu
            ./.agents/skills/xl1200-live-debug/SKILL.md
            ./LICENSE
            ./THIRD_PARTY_NOTICES.md
          ];
        };

        mcpSrc = lib.fileset.toSource {
          root = ./.;
          fileset = ./scripts/xl1200-mcp.py;
        };

        linuxArch = pkgs.stdenv.hostPlatform.uname.processor;

        mingwPkgs = pkgs.pkgsCross.mingw-msvcrt-x86_64;

        # nixos-26.11 cross-compilation fixes for MinGW-w64 glib, libslirp & sdl3
        glibWin = (mingwPkgs.glib.override {
          python3 = pkgs.python3;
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
              (lib.fileset.maybeMissing ./docs/reference/proprietary)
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
            inherit version;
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

          boot-prom = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-boot-prom";
            inherit version;
            src = promSrc;

            nativeBuildInputs = [ pkgs.sbcl ];

            buildPhase = ''
              runHook preBuild
              make -C prom IVASM="bash ../tools/ivasm/bin/ivasm" prom overlay
              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              mkdir -p "$out"
              cp prom/build/custom-rom.dump prom/build/115988-custom.bin \
                 prom/build/115989-custom.bin prom/build/custom-diag.flod "$out/"
              runHook postInstall
            '';
          };

          windows = mingwPkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-windows";
            inherit version;
            src = emuSrc;
            dontPatchShebangs = true;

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
              sh "${releaseExtrasSrc}/scripts/stage-release-extras.sh" \
                --stage "$out/bin" \
                --prom-dir "${self.packages.${system}.boot-prom}" \
                --platform windows \
                --arch x86_64 \
                --version "${version}" \
                --repo-root "${releaseExtrasSrc}"
              runHook postInstall
            '';
          };

          linux-bundle = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-linux-bundle";
            inherit version;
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
              bundle_name="ivory-xl1200-linux-${linuxArch}"
              stage="$PWD/$bundle_name"
              mkdir -p "$stage/bin" "$stage/lib"

              cp "${self.packages.${system}.default}/bin/ivory-xl1200" "$stage/bin/"
              cp "${self.packages.${system}.default}/bin/libivory_core.so" "$stage/bin/"
              cp "${self.packages.${system}.default}/bin/ivory-fep-convert" "$stage/bin/"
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

              # Locate bundled ld-linux dynamic loader (x86-64, aarch64, etc.)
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
              export IVORY_CORE_SO="\''${IVORY_CORE_SO:-\$HERE/bin/libivory_core.so}"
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

              sh "${releaseExtrasSrc}/scripts/stage-release-extras.sh" \
                --stage "$stage" \
                --prom-dir "${self.packages.${system}.boot-prom}" \
                --platform linux \
                --arch "${linuxArch}" \
                --version "${version}" \
                --repo-root "${releaseExtrasSrc}"

              runHook postBuild
            '';

            installPhase = ''
              runHook preInstall
              mkdir -p "$out"
              bundle_name="ivory-xl1200-linux-${linuxArch}"
              tar -C "$PWD" -czf "$out/$bundle_name.tar.gz" "$bundle_name"
              makeself --gzip --quiet "$PWD/$bundle_name" \
                "$out/$bundle_name.run" \
                "Ivory XL1200 Emulator (Linux ${linuxArch})" \
                ./ivory-xl1200
              runHook postInstall
            '';
          };

          site = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-site";
            inherit version;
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

          mcp = pkgs.stdenv.mkDerivation {
            pname = "ivory-xl1200-mcp";
            inherit version;
            src = mcpSrc;

            buildInputs = [ pkgs.python3 ];

            installPhase = ''
              runHook preInstall
              mkdir -p "$out/bin"
              install -m 755 scripts/xl1200-mcp.py "$out/bin/ivory-xl1200-mcp"
              runHook postInstall
            '';

            meta.mainProgram = "ivory-xl1200-mcp";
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
