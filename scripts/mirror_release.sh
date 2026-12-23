#!/usr/bin/env bash
# Copy a published release to the repo older KatiePoint builds update from.
#
#   scripts/mirror_release.sh <tag>          e.g. scripts/mirror_release.sh 2.1.0-rc4
#
# Builds up to 2.1.0-rc3 ask api.github.com/repos/InsiderPhD/crosspoint-reader for
# their updates and do not follow redirects, so that address has to stay a real repo
# with real releases. Run this after publishing a release on InsiderPhD/katiepoint.
# Needs `gh`, signed in with push access to both. Safe to run again: it replaces the
# copy's files and notes.
#
# SOURCE / MIRROR override the two repos.
set -euo pipefail

SOURCE="${SOURCE:-InsiderPhD/katiepoint}"
MIRROR="${MIRROR:-InsiderPhD/crosspoint-reader}"
TAG="${1:?usage: $0 <tag>}"

# After a rename one name redirects to the other: never write a copy onto its source.
if [[ "$(gh api "repos/$SOURCE" --jq .id)" == "$(gh api "repos/$MIRROR" --jq .id)" ]]; then
  echo "$SOURCE and $MIRROR are the same repo" >&2
  exit 1
fi

DIR="$(mktemp -d)"
trap 'rm -rf "$DIR"' EXIT

view() { gh release view "$TAG" -R "$SOURCE" --json "$1" --jq "$2"; }
if [[ "$(view isDraft .isDraft)" == true ]]; then
  echo "$TAG is a draft" >&2
  exit 1
fi
TITLE="$(view name .name)"
PRERELEASE="$(view isPrerelease .isPrerelease)"
view body .body | tr -d '\r' > "$DIR/notes.md"
# The images only: the reader looks for its own .bin, and the notes link the rest.
gh release download "$TAG" -R "$SOURCE" --pattern '*.bin' --dir "$DIR"

# The stable channel reads releases/latest, so follow what the source calls latest.
FLAGS=(--prerelease="$PRERELEASE")
if [[ "$(gh api "repos/$SOURCE/releases/latest" --jq .tag_name)" == "$TAG" ]]; then
  FLAGS+=(--latest)
else
  FLAGS+=(--latest=false)
fi

if gh release view "$TAG" -R "$MIRROR" > /dev/null 2>&1; then
  gh release edit "$TAG" -R "$MIRROR" --title "$TITLE" --notes-file "$DIR/notes.md" "${FLAGS[@]}" > /dev/null
  gh release upload "$TAG" -R "$MIRROR" --clobber "$DIR"/*.bin
else
  # GitHub lists releases by the date of the tagged commit and the pre-release channel
  # takes the first, so each copy gets a commit of its own.
  SHA="$(gh api "repos/$MIRROR/contents/LAST_RELEASE" --jq .sha 2> /dev/null)" || SHA=""
  COMMIT="$(gh api -X PUT "repos/$MIRROR/contents/LAST_RELEASE" -f message="release: $TAG" \
    -f content="$(printf '%s\n' "$TAG" | base64)" ${SHA:+-f sha="$SHA"} --jq .commit.sha)"
  gh release create "$TAG" -R "$MIRROR" --target "$COMMIT" --title "$TITLE" --notes-file "$DIR/notes.md" \
    "${FLAGS[@]}" "$DIR"/*.bin > /dev/null
fi

# What a reader does: no redirects, and its own file in the answer.
for path in "releases/latest" "releases?per_page=10"; do
  CODE="$(curl -s -o /dev/null -w '%{http_code}' "https://api.github.com/repos/$MIRROR/$path")"
  echo "$CODE  $MIRROR/$path"
  [[ "$CODE" == 200 ]] || { echo "older readers cannot check for updates" >&2; exit 1; }
done
echo "$TAG copied to $MIRROR"
