#!/bin/sh
set -eu
repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
binary=$(mktemp "${TMPDIR:-/tmp}/twclone-log-sanitize.XXXXXX")
trap 'rm -f "$binary"' EXIT HUP INT TERM
${CC:-cc} -I"$repo_root/src" \
  "$repo_root/tests.v2/test_log_sanitize.c" \
  "$repo_root/src/server_log.c" -lpthread -o "$binary"
"$binary"
