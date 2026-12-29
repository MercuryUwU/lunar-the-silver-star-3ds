#!/bin/bash
# GAME=lunar build_host.sh OUT [RCDIR]   PC build; RCDIR = translated code from recomp.py (without it: interpreter only)
set -e
R=$(cd "$(dirname "$0")/.." && pwd); OUT=$1; RC=$2; O=${OUT}_obj; mkdir -p $O
GAME=${GAME:-lunar}; CF="-I$R/games/$GAME -O2 -g -Wall -Wno-misleading-indentation -I$R/musashi -I$R/runtime -I$R/ext/ymfm"
SUB="-DM68K_SUB -include m68k_sub_names.h"
cc() { local s=$1 o=$O/$2; shift 2; [ $o -nt $s ] && [ -z "$(find $R/runtime $R/musashi $R/games/$GAME -name '*.h' -newer $o)" ] || gcc $CF "$@" -c $s -o $o; }
for f in m68kcpu m68kops; do cc $R/musashi/$f.c $f.o -w & cc $R/musashi/$f.c sub_$f.o -w $SUB & done
cc $R/musashi/softfloat/softfloat.c softfloat.o -w &
for f in md scd bios disc vdp ui rpg guide skip font main_host; do cc $R/runtime/$f.c $f.o & done
G=""; for f in $R/games/$GAME/*.c; do b=info_$(basename $f .c).o; cc $f $b; G="$G $O/$b"; done
wait
cc $R/runtime/cpu.c cpu.o; cc $R/runtime/cpu.c sub_cpu.o $SUB
cc $R/ext/z80/z80.c z80.o -w &
for f in $R/runtime/audio.cpp $R/ext/ymfm/ymfm_{opn,adpcm,ssg}.cpp; do o=$O/$(basename $f .cpp).o; [ $o -nt $f ] || g++ $CF -w -std=c++14 -c $f -o $o & done
wait
L=$O/norecomp.o
if [ -n "$RC" ]; then L=""; for f in $RC/*.c; do o=$RC/$(basename $f .c).o; L="$L $o"; X=""; case $f in *rcs_*) X="$SUB";; esac; echo "$f|$o|$X"; done > $O/list
  while IFS='|' read f o x; do [ $o -nt $f ] || echo "gcc $CF -w $x -c $f -o $o"; done < $O/list | xargs -P4 -I{} sh -c '{}'
  L=$(cut -d'|' -f2 $O/list | tr '\n' ' ')
else cc $R/runtime/norecomp.c norecomp.o; fi
g++ -o $OUT $O/{m68kcpu,m68kops,sub_m68kcpu,sub_m68kops,softfloat,md,scd,bios,disc,vdp,ui,rpg,guide,skip,font,main_host,cpu,sub_cpu,z80,audio,ymfm_opn,ymfm_adpcm,ymfm_ssg}.o $G $L -lm
