#!/usr/bin/env bash
# ./chips.sh <core.so> [cart ...]: the expansion-sound carts (default carts/*), a state loaded in a fresh process.
# Per cart: saved at frame 60, 120, 600, 3000 (NTSC), 120 PAL, 120 after 200 frames of play in the loading process
# (REPRO_PRE_RUN), 120 straight after another load (REPRO_PRE_LOAD). One line each.
set -u
core="$1"; shift
[ $# -gt 0 ] || set -- carts/*
keys='countdiff_frames=[0-9]+|maxdiff=[0-9]+|maxdiff_after3=[0-9]+|peak1A=[0-9]+|peak1B=[0-9]+'
for rom in "$@"; do
  pad=""; case "$rom" in *.nsf) pad="REPRO_NOPAD=1";; esac   # an NSF's pad buttons change the song
  for c in "60" "120" "600" "3000" "120 -o arq_nes_region=PAL" "120 PRE_RUN" "120 PRE_LOAD"; do
    env=""; set -- $c; n="$1"; shift
    case "${1:-}" in PRE_RUN) env="REPRO_PRE_RUN=200"; shift;; PRE_LOAD) env="REPRO_PRE_LOAD=1"; shift;; esac
    echo "$(basename "$rom") N=$c $(env $pad $env ./repro coldq "$core" "$rom" "$n" "$@" | grep RESULT | grep -oE "$keys" | tr '\n' ' ')"
  done
done
