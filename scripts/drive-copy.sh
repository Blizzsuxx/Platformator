#!/usr/bin/env bash
# Shared by dpush.sh and dpull.sh. Copy never removes destination-only files.
set -euo pipefail

direction=${1:-}
case "$direction" in
  push|pull) shift ;;
  *) echo "Use scripts/dpush.sh or scripts/dpull.sh" >&2; exit 2 ;;
esac

usage() {
  echo "Usage: d${direction}.sh {astra|gemini|context} [task-id] [--dry-run]" >&2
  exit 2
}

case "${1:-}" in
  astra)   folder=from_astra ;;
  gemini)  folder=from_gemini ;;
  context) folder=context ;;
  *) usage ;;
esac
shift

flags=(--update --progress)
if (( $# )) && [[ $1 != --dry-run ]]; then
  [[ $folder != context && $1 =~ ^[A-Za-z0-9][A-Za-z0-9_-]*$ ]] || usage
  folder+="/$1"
  shift
fi
if [[ ${1:-} == --dry-run ]]; then
  flags+=(--dry-run)
  shift
fi
(( $# == 0 )) || usage

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
local_path="$root/neon_gdrive/$folder"
remote_path="localgdrive:Platformator-Sync/$folder"

if [[ $direction == push ]]; then
  [[ -d $local_path ]] || { echo "Missing handoff directory: $local_path" >&2; exit 1; }
  exec rclone copy "$local_path" "$remote_path" "${flags[@]}"
else
  exec rclone copy "$remote_path" "$local_path" --drive-export-formats md "${flags[@]}"
fi
