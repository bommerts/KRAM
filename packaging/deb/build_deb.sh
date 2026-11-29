#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

VERSION="$(awk '/#define KRAM_APP_VERSION[[:space:]]+"/{gsub(/"/, "", $3); print $3}' include/kram.h)"
ARCH="${DEB_ARCH:-$(dpkg --print-architecture)}"
PKG_NAME="kram-archiver"
STAGE_DIR="$ROOT_DIR/obj/deb_stage"
OUT_DIR="$ROOT_DIR/dist"
OUT_DEB="$OUT_DIR/kram_${VERSION}_${ARCH}.deb"

echo "[1/4] Building kram CLI (v${VERSION}, ${ARCH})..."
make -j"$(nproc)" kram

echo "[2/4] Staging Debian package tree..."
rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/DEBIAN"
mkdir -p "$STAGE_DIR/usr/bin"
mkdir -p "$STAGE_DIR/usr/share/man/man1"
mkdir -p "$STAGE_DIR/usr/share/mime/packages"
mkdir -p "$STAGE_DIR/usr/share/doc/${PKG_NAME}"
mkdir -p "$OUT_DIR"

install -m 0755 kram "$STAGE_DIR/usr/bin/kram"
strip --strip-unneeded "$STAGE_DIR/usr/bin/kram" || true

gzip -9nc packaging/deb/kram.1 > "$STAGE_DIR/usr/share/man/man1/kram.1.gz"
chmod 0644 "$STAGE_DIR/usr/share/man/man1/kram.1.gz"

install -m 0644 packaging/deb/kram-archiver.xml "$STAGE_DIR/usr/share/mime/packages/kram-archiver.xml"
install -m 0644 README.md "$STAGE_DIR/usr/share/doc/${PKG_NAME}/README.md"
install -m 0644 debian/copyright "$STAGE_DIR/usr/share/doc/${PKG_NAME}/copyright"

INSTALLED_KB="$(du -sk "$STAGE_DIR/usr" | awk '{print $1}')"

cat > "$STAGE_DIR/DEBIAN/control" <<EOF
Package: ${PKG_NAME}
Version: ${VERSION}
Section: utils
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Depends: libc6, zlib1g, libzstd1, liblzma5
Provides: kram
Maintainer: KRAM Contributors <noreply@github.com>
Homepage: https://github.com/bommerts/KRAM
Description: Pure C17 multi-format lossless archiver (.kram, .krm, .zip, .rar, .arj)
 KRAM is a 100% bit-for-bit lossless compression format (.kram/.krm) and
 multi-format archiver written entirely in pure C17 with semantic domain
 transforms, FastCDC/BLAKE3 deduplication, Zstd, LZMA2, rANS, and optional
 CUDA neural compression, plus native ZIP/ZIP64, RAR5/RAR4, and ARJ support.
EOF

cat > "$STAGE_DIR/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ] && command -v update-mime-database >/dev/null 2>&1; then
    update-mime-database /usr/share/mime >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "$STAGE_DIR/DEBIAN/postinst"

cat > "$STAGE_DIR/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if command -v update-mime-database >/dev/null 2>&1; then
    update-mime-database /usr/share/mime >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "$STAGE_DIR/DEBIAN/postrm"

echo "[3/4] Building ${OUT_DEB}..."
dpkg-deb --build --root-owner-group "$STAGE_DIR" "$OUT_DEB"

echo "[4/4] Inspecting package metadata..."
dpkg-deb --info "$OUT_DEB"
dpkg-deb --contents "$OUT_DEB"
echo "BUILT ${OUT_DEB} OK!"
