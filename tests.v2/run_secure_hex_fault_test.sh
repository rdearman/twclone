#!/bin/sh
set -eu
repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
binary=$(mktemp "${TMPDIR:-/tmp}/twclone-secure-hex-fault.XXXXXX")
trap 'rm -f "$binary"' EXIT HUP INT TERM
${CC:-cc} -D_GNU_SOURCE -I"$repo_root/src" \
  "$repo_root/tests.v2/test_secure_hex_fault.c" \
  "$repo_root/src/secure_hex.c" -o "$binary"
"$binary"
