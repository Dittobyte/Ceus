#!/usr/bin/env bash
# Build and package only the Ceus Mod Loader for the current platform:
#   Windows x64 -> ${OUT_DIR}/ceus-modloader-<version>-windows-x64.zip
#   Linux x64   -> ${OUT_DIR}/ceus-modloader-<version>-linux-x64.tar.gz
# Each archive unpacks to ONE top-level directory holding the shared library, VERSION, and LICENSE-modtopia.txt
# (as expected by Dittobyte Launcher's ceus_component.rs / components_cmds.rs).
set -euo pipefail
cd "$(dirname "$0")/../.."

VERSION=$(tr -d '\r\n ' < modloader/VERSION)
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "dist-modloader: invalid modloader/VERSION ($VERSION)" >&2; exit 1; }

B="${B:-build/modloader-dist}"
OUT_DIR="${OUT_DIR:-build/dist}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
UNAME=$(uname -s)

case "$UNAME" in
  MINGW*|MSYS*|CYGWIN*|Windows_NT) PLATFORM=windows ;;
  Linux) PLATFORM=linux ;;
  *) echo "dist-modloader: unsupported platform $UNAME" >&2; exit 1 ;;
esac

mkdir -p "$OUT_DIR"

if [ "$PLATFORM" = windows ]; then
  unset INCLUDE LIB LIBPATH
  if ! command -v clang >/dev/null 2>&1; then
    for candidate in \
      "/d/a/_temp/setup-msys2/msys64/ucrt64/bin" \
      "/d/a/_temp/setup-msys2/ucrt64/bin" \
      "/c/msys64/msys64/ucrt64/bin" \
      "/c/msys64/ucrt64/bin" \
      "/c/hostedtoolcache/windows/msys64/ucrt64/bin"; do
      if [ -x "$candidate/clang.exe" ]; then
        export PATH="$candidate:${candidate%/ucrt64/bin}/usr/bin:$PATH"
        break
      fi
    done
  fi
  TAR_BIN="tar"
  command -v /c/Windows/System32/tar.exe >/dev/null 2>&1 && TAR_BIN="/c/Windows/System32/tar.exe"

  make -j"$JOBS" B="$B" "$B/modloader/ceus-modloader.dll"
  # Verify no non-Windows DLL dependencies (the loader is linked with -static).
  if command -v ldd >/dev/null 2>&1; then
    extra=$(ldd "$B/modloader/ceus-modloader.dll" | awk 'tolower($3) !~ /^\/c\/windows\// && $3 != "" {print $3}')
    if [ -n "$extra" ]; then
      echo "dist-modloader: unexpected DLL dependency in ceus-modloader.dll:" >&2
      echo "$extra" >&2
      exit 1
    fi
  fi

  PACKAGE="ceus-modloader-$VERSION-windows-x64"
  OUT="$OUT_DIR/$PACKAGE.zip"
  stage=$(mktemp -d "$OUT_DIR/modloader-stage.XXXXXXXX")
  trap 'rm -rf "$stage"' EXIT
  mkdir "$stage/$PACKAGE"
  cp "$B/modloader/ceus-modloader.dll" "$B/modloader/VERSION" "$B/modloader/LICENSE-modtopia.txt" "$stage/$PACKAGE/"
  rm -f "$OUT"
  (cd "$stage" && "$TAR_BIN" -a -cf "$PACKAGE.zip" "$PACKAGE")
  mv -f "$stage/$PACKAGE.zip" "$OUT"

  list=$("$TAR_BIN" -tf "$OUT" | sed 's|^\./||')
  for f in ceus-modloader.dll VERSION LICENSE-modtopia.txt; do
    printf '%s\n' "$list" | grep -Fx "$PACKAGE/$f" >/dev/null || { echo "dist-modloader: missing $PACKAGE/$f in $OUT" >&2; exit 1; }
  done
  bad=$(printf '%s\n' "$list" | grep -v -E "^$PACKAGE/(ceus-modloader\.dll|VERSION|LICENSE-modtopia\.txt)?$" || true)
  if [ -n "$bad" ]; then
    echo "dist-modloader: unexpected archive entries in $OUT:" >&2
    echo "$bad" >&2
    exit 1
  fi
  echo "Packaged: $OUT"
  printf '%s\n' "$list"
else
  make -j"$JOBS" B="$B" "$B/modloader/libceus-modloader.so"

  PACKAGE="ceus-modloader-$VERSION-linux-x64"
  OUT="$OUT_DIR/$PACKAGE.tar.gz"
  stage=$(mktemp -d "$OUT_DIR/modloader-stage.XXXXXXXX")
  trap 'rm -rf "$stage"' EXIT
  mkdir "$stage/$PACKAGE"
  cp "$B/modloader/libceus-modloader.so" "$B/modloader/VERSION" "$B/modloader/LICENSE-modtopia.txt" "$stage/$PACKAGE/"
  if command -v llvm-strip >/dev/null 2>&1; then
    llvm-strip --strip-debug "$stage/$PACKAGE/libceus-modloader.so"
  elif command -v strip >/dev/null 2>&1; then
    strip --strip-debug "$stage/$PACKAGE/libceus-modloader.so"
  fi
  chmod 0755 "$stage/$PACKAGE/libceus-modloader.so"
  chmod 0644 "$stage/$PACKAGE/VERSION" "$stage/$PACKAGE/LICENSE-modtopia.txt"

  SYSTEM_LIBS='^(libc|libm|libdl|libpthread|librt|libgcc_s)\.so|^ld-linux'
  for n in $(readelf -d "$stage/$PACKAGE/libceus-modloader.so" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
    if ! [[ $n =~ $SYSTEM_LIBS ]]; then
      echo "dist-modloader: libceus-modloader.so needs non-system library $n" >&2
      exit 1
    fi
  done

  rm -f "$OUT"
  tar -C "$stage" --owner=0 --group=0 -czf "$OUT" "$PACKAGE"

  list=$(tar -tzf "$OUT" | sed 's|^\./||')
  for f in libceus-modloader.so VERSION LICENSE-modtopia.txt; do
    printf '%s\n' "$list" | grep -Fx "$PACKAGE/$f" >/dev/null || { echo "dist-modloader: missing $PACKAGE/$f in $OUT" >&2; exit 1; }
  done
  bad=$(printf '%s\n' "$list" | grep -v -E "^$PACKAGE/(libceus-modloader\.so|VERSION|LICENSE-modtopia\.txt)?$" || true)
  if [ -n "$bad" ]; then
    echo "dist-modloader: unexpected archive entries in $OUT:" >&2
    echo "$bad" >&2
    exit 1
  fi
  echo "Packaged: $OUT"
  printf '%s\n' "$list"
fi
