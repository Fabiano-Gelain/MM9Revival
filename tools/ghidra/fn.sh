#!/bin/sh
# Print decompiled functions from re/exports/<name>.c by entry VA: tools/ghidra/fn.sh <name> <hexVA>...
n=$1; shift
for a in "$@"; do
  a=${a#0x}
  awk -v a="$a" '/^\/\/== /{p=($2""==a"")} p' "re/exports/$n.c" | grep -v '^\s*$'
done
