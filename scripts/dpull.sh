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

dry_run=0
flags=(--update --verbose --stats=0)
if [[ ${1:-} == --dry-run ]]; then
  dry_run=1
  flags+=(--dry-run)
  shift
fi
(( $# == 0 )) || usage

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
dest="$root/neon_gdrive/$folder"

tmp_log=$(mktemp)
trap 'rm -f "$tmp_log"' EXIT

rc=0
rclone copy "localgdrive:Platformator-Sync/$folder" "$dest" \
  --drive-export-formats md "${flags[@]}" 2>"$tmp_log" || rc=$?

if (( rc != 0 )); then
  cat "$tmp_log" >&2
  exit "$rc"
fi

mapfile -t pulled < <(
  sed -nE 's/^.* (INFO|NOTICE)[[:space:]]*: (.+): (Copied \(.*\)|Skipped copy as --dry-run is set.*)$/\2 (\3)/p' "$tmp_log"
)

if (( ${#pulled[@]} == 0 )); then
  if (( dry_run )); then
    echo "Dry run ($folder): no new or updated files."
  else
    echo "Up to date ($folder): no new or updated files."
  fi
else
  if (( dry_run )); then
    echo "Would pull ${#pulled[@]} file(s) into neon_gdrive/$folder:"
  else
    echo "Pulled ${#pulled[@]} file(s) into neon_gdrive/$folder:"
  fi
  for item in "${pulled[@]}"; do
    echo "  $item"
  done
fi
