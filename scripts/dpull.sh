#!/usr/bin/env bash
# Pull returned Gemini work. Task instructions and prerequisites live in Git.
set -euo pipefail

usage() {
  echo "Usage: dpull.sh gemini [task-id] [--dry-run]" >&2
  exit 2
}

[[ ${1:-} == gemini ]] || usage
shift
folder=from_gemini
if (( $# )) && [[ $1 != --dry-run ]]; then
  [[ $1 =~ ^[A-Za-z0-9][A-Za-z0-9_-]*$ ]] || usage
  folder+="/$1"
  shift
fi

flags=(--update --progress)
if [[ ${1:-} == --dry-run ]]; then
  flags+=(--dry-run)
  shift
fi
(( $# == 0 )) || usage

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
exec rclone copy "localgdrive:Platformator-Sync/$folder" "$root/neon_gdrive/$folder" \
  --drive-export-formats md "${flags[@]}"
