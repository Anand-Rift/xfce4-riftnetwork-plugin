#!/usr/bin/env bash
set -euo pipefail

# Move to the repository root regardless of where the script is called from
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$REPO_DIR"

EXPECTED_PASS="anandrift"
PKGNAME="xfce4-riftnetwork-plugin"

echo "========================================"
echo "  $PKGNAME release helper"
echo "========================================"
echo

# 1. Show edited files
echo "--- Checking working tree ---"
if [ -n "$(git status --porcelain)" ]; then
  git status --short
  echo
  git diff --stat
else
  echo "No uncommitted changes."
fi
echo

# 2. Show old/latest tag
OLD_TAG="$(git describe --tags --abbrev=0 2>/dev/null || echo "none")"
CURRENT_VER="$(grep -m1 '^pkgver=' PKGBUILD | cut -d= -f2)"
echo "Old tag:         $OLD_TAG"
echo "Current pkgver:  $CURRENT_VER"
echo

# 3. Ask for new tag name
read -r -p "Enter new tag (e.g. v0.5.1 or 0.5.1): " RAW_TAG
if [ -z "$RAW_TAG" ]; then
  echo "Aborted: tag cannot be empty."
  exit 1
fi

VER="${RAW_TAG#v}"
NEW_TAG="v${VER}"

if git rev-parse "$NEW_TAG" >/dev/null 2>&1; then
  echo "Error: tag '$NEW_TAG' already exists."
  exit 1
fi

echo "New version:     $VER"
echo "New tag:         $NEW_TAG"
echo

# 4. Update PKGBUILD and meson.build versions
sed -i "s/^pkgver=.*/pkgver=${VER}/" PKGBUILD
sed -i "s/^\([[:space:]]*version:[[:space:]]*\)'[^']*'/\\1'${VER}'/" meson.build
echo "Updated PKGBUILD (pkgver=${VER}) and meson.build (version: '${VER}')."
echo

# 5. Test-build PKGBUILD in a clean temp directory (won't clutter src/ or pkg/)
echo "--- Running PKGBUILD build test in temp dir ---"
TMP_BUILD="$(mktemp -d)"
trap 'rm -rf "$TMP_BUILD"' EXIT

cp -a PKGBUILD meson.build meson_options.txt data src "$TMP_BUILD/"
[ -f LICENSE ] && cp -a LICENSE "$TMP_BUILD/"
[ -f README.md ] && cp -a README.md "$TMP_BUILD/"
[ -f CHANGELOG.md ] && cp -a CHANGELOG.md "$TMP_BUILD/"

(
  cd "$TMP_BUILD"
  PKGDEST="$TMP_BUILD/out" makepkg -f --noconfirm
)
echo "Build succeeded! Built package:"
ls -lh "$TMP_BUILD/out/"
echo

# 6. Ask for custom password before committing/pushing
read -r -s -p "Enter push password: " INPUT_PASS
echo
if [ "$INPUT_PASS" != "$EXPECTED_PASS" ]; then
  echo "Wrong password! Aborting before commit/tag/push."
  exit 1
fi
echo

# 7. Commit (if anything changed), tag, build zip, and push
git add -A
if ! git diff --cached --quiet; then
  git commit -m "Release ${NEW_TAG}"
else
  echo "No file changes to commit; tagging current HEAD."
fi

git tag -a "$NEW_TAG" -m "Release ${NEW_TAG}"

ZIP_OUT="$(dirname "$REPO_DIR")/${PKGNAME}-${VER}.zip"
git archive --format=zip --prefix="${PKGNAME}-${VER}/" -o "$ZIP_OUT" "$NEW_TAG"
echo "Created release archive: $ZIP_OUT"

echo "Pushing main and $NEW_TAG to origin..."
git push origin main
git push origin "$NEW_TAG"

# 8. Create GitHub Release with zip if gh CLI is installed
if command -v gh >/dev/null 2>&1; then
  echo "Creating GitHub release $NEW_TAG..."
  gh release create "$NEW_TAG" "$ZIP_OUT" --title "$NEW_TAG" --generate-notes
else
  echo
  echo "Tag $NEW_TAG pushed!"
  echo "Note: 'gh' CLI is not installed, so attach the zip manually on GitHub:"
  echo "  Zip: $ZIP_OUT"
  echo "  URL: https://github.com/Anand-Rift/${PKGNAME}/releases/new?tag=${NEW_TAG}"
fi
