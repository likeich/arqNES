#!/usr/bin/env bash
# ./matrix.sh <core.so> <rom1.nes> [rom2.nes ...]: cold restore at frame 60, 120, 600, 3000 for NTSC (the ROM's own region), PAL, Dendy and a custom mixer;
# warm restore, rewind and the mixer state-bytes check. One RESULT line each.
set -u
core="$1"; shift
declare -A cfg=( [ntsc]="" [pal]="-o arq_nes_region=PAL" [dendy]="-o arq_nes_region=Dendy" [mixer]="-o arq_nes_volume_pulse1=50% -o arq_nes_pan_pulse2=Left -o arq_nes_pan_triangle=Right" )
for rom in "$@"; do
  for c in ntsc pal dendy mixer; do for n in 60 120 600 3000; do
    # shellcheck disable=SC2086
    echo "rom=$(basename "$rom") cfg=$c $(./repro coldq "$core" "$rom" $n ${cfg[$c]} | grep '^RESULT')"
  done; done
  for c in ntsc mixer; do
    for n in 60 120 600 3000; do echo "rom=$(basename "$rom") cfg=$c $(./repro warm "$core" "$rom" $n ${cfg[$c]} | grep '^RESULT')"; done
    for n in 60 600; do echo "rom=$(basename "$rom") cfg=$c $(./repro rewind "$core" "$rom" $n ${cfg[$c]} | grep '^RESULT')"; done
  done
  echo "rom=$(basename "$rom") cfg=mixer $(./repro bytes "$core" "$rom" 600 --vs -o arq_nes_volume_pulse1=50% -o arq_nes_pan_pulse2=Left | grep '^RESULT')"
done
