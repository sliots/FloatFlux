#!/usr/bin/env bash
# Compare FloatFlux against WavPack on a directory of WAV files.
# usage: tools/bench_vs_wavpack.sh <wav-dir> [ffx-binary]
set -euo pipefail
DIR=${1:?wav directory}
FFX=${2:-./ffx}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
now() { perl -MTime::HiRes=time -e 'printf "%.3f", time'; }
total=$(cat "$DIR"/*.wav | wc -c)

ffx_run() {  # level threads
  local t0 t1 t2 sz
  t0=$(now); for f in "$DIR"/*.wav; do "$FFX" -q -y "$1" -j "$2" "$f" -o "$TMP/$(basename "${f%.wav}").fflx"; done
  t1=$(now); for f in "$TMP"/*.fflx; do "$FFX" -q -y -d -j "$2" "$f" -o "$TMP/out.wav"; done
  t2=$(now); sz=$(cat "$TMP"/*.fflx | wc -c)
  perl -e "printf \"| ffx %-4s | %-7s | %6.2f%% | %6.2fs | %6.2fs |\n\", '$1', '$3', 100*$sz/$total, $t1-$t0, $t2-$t1"
  rm -f "$TMP"/*.ffx
}
wv_run() {  # mode threadflag label
  local t0 t1 t2 sz
  t0=$(now); for f in "$DIR"/*.wav; do wavpack -q -y $2 $1 "$f" -o "$TMP/$(basename "${f%.wav}").wv"; done
  t1=$(now); for f in "$TMP"/*.wv; do wvunpack -q -y $2 "$f" -o "$TMP/out.wav"; done
  t2=$(now); sz=$(cat "$TMP"/*.wv | wc -c)
  perl -e "printf \"| wv  %-6s | %-7s | %6.2f%% | %6.2fs | %6.2fs |\n\", '${1:-(def)}', '$3', 100*$sz/$total, $t1-$t0, $t2-$t1"
  rm -f "$TMP"/*.wv
}
echo "corpus: $(ls "$DIR"/*.wav | wc -l | tr -d ' ') files, $((total / 1048576)) MiB"
echo "| codec | threads | size | encode | decode |"
echo "|---|---|---|---|---|"
for l in -0 -1 -2 -3; do ffx_run $l 0 all; done
for l in -0 -1 -2; do ffx_run $l 1 1; done
for m in -f "" -h -hh -hhx3; do wv_run "$m" "" all; done
for m in "" -hh; do wv_run "$m" --no-threads 1; done
