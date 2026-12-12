#!/bin/sh
# axp2101_cfg host tests (warnings are errors, sanitizers on).
set -e
D=$(cd "$(dirname "$0")/.." && pwd)
OUT=${TMPDIR:-/tmp}/axp2101_cfg_test.$$
cc -std=c99 -Wall -Wextra -Werror -Wconversion -fsanitize=address,undefined -g -I"$D" "$D/axp2101_cfg.c" "$D/tests/test_axp2101_cfg.c" -o "$OUT"
"$OUT"
rm -f "$OUT"
