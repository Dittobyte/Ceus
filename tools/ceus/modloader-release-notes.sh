#!/usr/bin/env bash
# Build release notes for modloader-v<version> from modloader/CHANGELOG.md.
set -euo pipefail
cd "$(dirname "$0")/../.."
version=${1:-$(tr -d '\r\n ' < modloader/VERSION)}
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "Invalid modloader VERSION: $version" >&2; exit 1; }
tag="modloader-v$version"
entry=$(awk -v tag="$tag" '
  /^\[All / { exit }
  /^## / {
    if (found) exit
    found = ($2 == tag || index($2, "[" tag "](") == 1)
    next
  }
  found && !started && /^[[:space:]]*$/ { next }
  found { started = 1; print }
' modloader/CHANGELOG.md)
if [[ $entry != "- "?* ]]; then
  echo "Expected a modloader/CHANGELOG.md section for $tag starting with a bullet list." >&2
  exit 1
fi
cat <<EOF
## What's new

$entry

## Installation

Dittobyte Launcher installs and updates Ceus Mod Loader automatically. For manual installation, unpack the archive for your platform and place its files (\`ceus-modloader.dll\` on Windows or \`libceus-modloader.so\` on Linux, \`VERSION\`, and \`LICENSE-modtopia.txt\`) in \`modloader/\` inside your Ceus data folder.
EOF
