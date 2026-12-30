#!/bin/sh
# see bbnet_big.c
cd "$(dirname "$0")" && T=$(mktemp -d) && clang -w -O1 -fsanitize=address -o "$T/t" bbnet_big.c && "$T/t" "$@"; r=$?; rm -r "$T"; exit $r
