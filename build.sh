#!/bin/sh
# Dospeka build script for Linux (and the portable core and engine on macOS
# and other POSIX systems). Everything goes to build/linux/.
#
# Usage: ./build.sh [app|test|deb|clean]
#   app    (default) tests and the GTK 3 app build/linux/dospeka
#   test   tests only
#   deb    the app, then a Debian package in build/linux/ (dpkg-deb)
#   clean  remove build/linux
#
# Debian packages needed for the app:
#   build-essential pkg-config libgtk-3-dev libpulse-dev
set -eu

cd "$(dirname "$0")"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--O2 -Wall -Wextra}"
OUT=build/linux
CORE="src/core/dsbuf.c src/core/sha1.c src/core/http.c src/core/ws.c src/core/pcm.c src/core/png.c src/core/qr.c src/core/icon.c"
ENGINE="src/engine/os.c src/engine/netif.c src/engine/server.c $OUT/gen/client_page.c"
VERSION=$(sed -n 's/^#define DOSPEKA_VERSION_STR *"\(.*\)"/\1/p' src/version.h)
GTK_SRC="src/platform/gtk/main.c src/platform/gtk/capture_pulse.c"
MODE="${1:-app}"

if [ "$MODE" = "clean" ]; then
    rm -rf "$OUT"
    echo "Cleaned."
    exit 0
fi

mkdir -p "$OUT/gen"

echo "[1/4] Embedding the web page..."
# shellcheck disable=SC2086
$CC -std=c99 $CFLAGS tools/embed.c -o "$OUT/embed"
"./$OUT/embed" web/client.html ds_client_page "$OUT/gen/client_page.c"

echo "[2/4] Building and running tests..."
# The core is C99; the engine uses POSIX threads and sockets. On macOS,
# _POSIX_C_SOURCE alone hides the BSD network headers (net/if.h,
# getifaddrs), so the Darwin extensions are asked for as well.
POSIX_DEFS="-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE"
[ "$(uname -s)" = "Darwin" ] && POSIX_DEFS="$POSIX_DEFS -D_DARWIN_C_SOURCE"
# shellcheck disable=SC2086
$CC -std=c99 -Wpedantic $POSIX_DEFS $CFLAGS -Isrc \
    tests/test_main.c tests/test_core.c tests/test_qr.c tests/test_engine.c $CORE $ENGINE \
    -lpthread -lm -o "$OUT/test_dospeka"
"./$OUT/test_dospeka"
[ "$MODE" = "test" ] && exit 0

echo "[3/4] Drawing the icon..."
# shellcheck disable=SC2086
$CC -std=c99 $CFLAGS -Isrc tools/mkicon.c src/core/icon.c src/core/png.c src/core/dsbuf.c -lm -o "$OUT/mkicon"
"./$OUT/mkicon" --png 256 "$OUT/dospeka.png"

if ! pkg-config --exists gtk+-3.0 libpulse 2>/dev/null; then
    echo "GTK 3 or PulseAudio development files not found"
    echo "(Debian: sudo apt install pkg-config libgtk-3-dev libpulse-dev)."
    echo "Built and tested the core and the engine only."
    [ "$MODE" = "deb" ] && exit 1
    exit 0
fi

echo "[4/4] Building dospeka (GTK 3)..."
# shellcheck disable=SC2046,SC2086
$CC -std=c11 -D_DEFAULT_SOURCE $CFLAGS -Isrc $GTK_SRC $CORE $ENGINE \
    $(pkg-config --cflags --libs gtk+-3.0 libpulse) -lpthread -lm -o "$OUT/dospeka"
echo "Done: $OUT/dospeka"

if [ "$MODE" = "deb" ]; then
    ARCH=$(dpkg --print-architecture)
    # Stage outside the source tree: on mounted Windows drives (WSL) every
    # file looks world-writable, which dpkg-deb refuses.
    PKG=$(mktemp -d)
    chmod 755 "$PKG"
    mkdir -p "$PKG/DEBIAN" "$PKG/usr/bin" "$PKG/usr/share/applications" "$PKG/usr/share/doc/dospeka" \
             "$PKG/usr/share/icons/hicolor/256x256/apps"
    install -m 755 "$OUT/dospeka" "$PKG/usr/bin/dospeka"
    install -m 644 "$OUT/dospeka.png" "$PKG/usr/share/icons/hicolor/256x256/apps/dospeka.png"
    install -m 644 packaging/linux/io.github.dogukansahil.Dospeka.desktop \
        "$PKG/usr/share/applications/io.github.dogukansahil.Dospeka.desktop"
    install -m 644 LICENSE "$PKG/usr/share/doc/dospeka/copyright"
    DEPS="libgtk-3-0 | libgtk-3-0t64, libpulse0"
    SIZE=$(du -sk "$PKG/usr" | cut -f1)
    cat > "$PKG/DEBIAN/control" <<EOF
Package: dospeka
Version: $VERSION
Section: sound
Priority: optional
Architecture: $ARCH
Depends: $DEPS
Replaces: dobrowserspeaker
Conflicts: dobrowserspeaker
Installed-Size: $SIZE
Maintainer: Dospeka contributors <https://github.com/dogukansahil/Dospeka>
Homepage: https://github.com/dogukansahil/Dospeka
Description: play your PC's sound on any device with a browser
 Dospeka streams what the computer plays to phones, tablets and laptops
 on the same network. They open an address (or scan a QR code) in their
 browser and tap Start; nothing is installed on them. Written in plain C
 with no bundled libraries.
EOF
    dpkg-deb --root-owner-group --build "$PKG" "$OUT/dospeka_${VERSION}_${ARCH}.deb" >/dev/null
    rm -rf "$PKG"
    echo "Package: $OUT/dospeka_${VERSION}_${ARCH}.deb"
fi
