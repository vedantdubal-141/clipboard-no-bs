#!/usr/bin/env bash
# Build the release tarballs for clipboard-no-bs.
#
#   packaging/make-release.sh [VERSION] [RAVEN_SDK_GNU_STATIC_DIR]
#
# Produces in ./dist/:
#   clipboard-no-bs-<version>.tar.gz      public tree + vendored Raven SDK
#                                         (offline build, most distros)
#   clipboard-no-bs-<version>-src.tar.gz  public tree only (builds Raven
#                                         from source: musl distros, Nix)
# plus SHA256SUMS for both.
set -euo pipefail
VERSION="${1:-0.0.2}"
SDK="${2:-raven-sdk/gnu-static}"
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if [ ! -d "$ROOT/$SDK" ] && [ ! -d "$SDK" ]; then
    echo "make-release: SDK tree not found at $SDK (pass its path as \$2)" >&2
    exit 1
fi
OUT="$ROOT/dist"
mkdir -p "$OUT"
TOP="clipboard-no-bs-$VERSION"

rm -rf "$OUT/$TOP" "$OUT/$TOP-src"
mkdir -p "$OUT/$TOP" "$OUT/$TOP-src"
# archive the PUBLIC branch tree (no doc/, distros/, or tracked SDK):
# run this on the public branch, or pass a ref as $3
REF="${3:-public}"
for tree in "$OUT/$TOP" "$OUT/$TOP-src"; do
    git -C "$ROOT" archive "$REF" | tar -x -C "$tree"
    rm -rf "$tree/doc" "$tree/distros" "$tree/raven-sdk" "$tree/dist"
done
# git archive keeps the repo root as top level; rename to the package dir
for d in "$OUT/$TOP" "$OUT/$TOP-src"; do :; done
# SDK tarball: insert the vendored static SDK
mkdir -p "$OUT/$TOP/raven-sdk"
cp -a "$SDK" "$OUT/$TOP/raven-sdk/gnu-static"

tar -czf "$OUT/$TOP.tar.gz" -C "$OUT" "$TOP"
tar -czf "$OUT/$TOP-src.tar.gz" -C "$OUT" "$TOP-src"
rm -rf "$OUT/$TOP" "$OUT/$TOP-src"
(cd "$OUT" && sha256sum clipboard-no-bs-$VERSION.tar.gz clipboard-no-bs-$VERSION-src.tar.gz > SHA256SUMS)
echo "wrote $OUT/$TOP.tar.gz and $OUT/$TOP-src.tar.gz"
