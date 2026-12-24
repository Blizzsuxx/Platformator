#!/usr/bin/env bash
set -euo pipefail

LOCAL_ROOT="/home/user/Projects/Platformator/neon_gdrive"
REMOTE_ROOT="localgdrive:Platformator-Sync"

case "${1:-}" in
  astra)   SUB="from_astra" ;;
  gemini)  SUB="from_gemini" ;;
  context) SUB="context" ;;
  *)
    echo "Usage: dpush {astra|gemini|context}" >&2
    exit 1
    ;;
esac

rclone copy \
  "${LOCAL_ROOT}/${SUB}" \
  "${REMOTE_ROOT}/${SUB}" \
  --update \
  --progress