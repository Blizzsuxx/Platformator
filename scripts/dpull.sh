#!/usr/bin/env bash
set -euo pipefail

LOCAL_ROOT="/home/user/Projects/Platformator/neon_gdrive"
REMOTE_ROOT="localgdrive:Platformator-Sync"

case "${1:-}" in
  astra)   SUB="from_astra" ;;
  gemini)  SUB="from_gemini" ;;
  context) SUB="context" ;;
  *)
    echo "Usage: dpull {astra|gemini|context}" >&2
    exit 1
    ;;
esac

mkdir -p "${LOCAL_ROOT}/${SUB}"
rclone copy \
  "${REMOTE_ROOT}/${SUB}" \
  "${LOCAL_ROOT}/${SUB}" \
  --update \
  --drive-export-formats md \
  --progress