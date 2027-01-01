#!/usr/bin/env bash
# Dittobyte shows the first five bullets under "What's new" on the game overview.
set -euo pipefail
cd "$(dirname "$0")/../.."

version=""
skip_media_check="${CEUS_SKIP_MEDIA_CHECK:-0}"
media_args=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-media-check)
      skip_media_check=1
      shift
      ;;
    --media-assets-json)
      [[ $# -ge 2 ]] || { echo "release-notes.sh: --media-assets-json requires a path" >&2; exit 2; }
      media_args+=(--media-assets-json "$2")
      shift 2
      ;;
    --media-assets-json=*)
      media_args+=(--media-assets-json "${1#*=}")
      shift
      ;;
    --repo)
      [[ $# -ge 2 ]] || { echo "release-notes.sh: --repo requires OWNER/REPO" >&2; exit 2; }
      media_args+=(--repo "$2")
      shift 2
      ;;
    --repo=*)
      media_args+=(--repo "${1#*=}")
      shift
      ;;
    -*)
      echo "release-notes.sh: unknown option: $1" >&2
      exit 2
      ;;
    *)
      if [[ -n "$version" ]]; then
        echo "release-notes.sh: unexpected extra argument: $1" >&2
        exit 2
      fi
      version="$1"
      shift
      ;;
  esac
done

version=${version:-$(bash tools/ceus/version.sh)}
entry=$(awk -v tag="v$version" '
  /^\[All releases\]/ { exit }
  /^## / {
    if (found) exit
    found = ($2 == tag || index($2, "[" tag "](") == 1)
    next
  }
  found && !started && /^[[:space:]]*$/ { next }
  found { started = 1; print }
' CHANGELOG.md)
if [[ $entry != "- "?* ]]; then
  echo "Expected a CHANGELOG.md section for v$version starting with a bullet list." >&2
  exit 1
fi

if [[ "$skip_media_check" != 1 ]]; then
  py=${PYTHON:-}
  if [[ -z "$py" ]]; then
    if command -v python3 >/dev/null 2>&1 && python3 --version >/dev/null 2>&1; then
      py=python3
    elif command -v python >/dev/null 2>&1 && python --version >/dev/null 2>&1; then
      py=python
    else
      echo "release-notes.sh: python3 or python is required to verify media links (or pass --skip-media-check)." >&2
      exit 1
    fi
  fi
  {
    printf "## What's new\n\n%s\n\n" "$entry"
    cat .github/RELEASE_NOTES.md
  } | "$py" tools/ceus/check-release-media.py "${media_args[@]}"
fi

printf "## What's new\n\n%s\n\n" "$entry"
cat .github/RELEASE_NOTES.md
