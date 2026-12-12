#!/bin/sh
set -eu
repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
binary=$(mktemp "${TMPDIR:-/tmp}/twclone-ratelimit.XXXXXX")
trap 'rm -f "$binary"' EXIT HUP INT TERM
${CC:-cc} -DTWCLONE_RATELIMIT_TESTING -DRL_MAX_ENTRIES=8 \
  -DRL_ENTRY_IDLE_TTL_SEC=60 -I"$repo_root/src" \
  "$repo_root/tests.v2/test_ratelimit.c" \
  "$repo_root/src/server_ratelimit.c" -lpthread -o "$binary"
"$binary"
