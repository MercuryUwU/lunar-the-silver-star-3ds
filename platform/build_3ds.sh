#!/bin/bash
# build_3ds.sh GAME OUTDIR [RCDIR]  -> <Name>.3dsx and <Name>.cia        (GAME = a folder in games/)
# Tools: devkitARM with libctru, citro2d, citro3d in /opt/devkitpro; bannertool and makerom in the PATH. EXTRA="-D..." adds compiler options.
set -e
cd "$(dirname "$0")/.."; R=$PWD; G=games/$1; mkdir -p "$2"; O=$(cd "$2" && pwd); RC=$3
. $G/game.conf
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}; export DEVKITARM=${DEVKITARM:-$DEVKITPRO/devkitARM}
export PATH=$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH
OPENDSP=${OPENDSP:-ext/opendsp}
mkdir -p $O/obj; rm -f $O/obj/main_3ds.o $O/obj/ui.o $O/obj/info*.o $O/obj/norecomp.o
ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
CF="${OPT:--O2} $ARCH -mword-relocations -ffunction-sections -fdata-sections -fno-strict-aliasing -D_GNU_SOURCE -D__3DS__ -Imusashi -Iruntime -Iext/ymfm -I$G -I$DEVKITPRO/libctru/include -I$OPENDSP/include $EXTRA"
SUB="-DM68K_SUB -include m68k_sub_names.h"
new=$(find runtime musashi $G -name '*.h' -printf '%T@ %p\n' | sort -n | tail -1 | cut -d' ' -f2)
job() { local o=$O/obj/$1.o s=$2; shift 2; [ $o -nt $s ] && [ $o -nt $new ] || echo "$* -c $s -o $o"; }
{
for f in m68kcpu m68kops; do job $f musashi/$f.c -w; job sub_$f musashi/$f.c -w $SUB; done
job softfloat musashi/softfloat/softfloat.c -w; job z80 ext/z80/z80.c -w
job cpu runtime/cpu.c -w; job sub_cpu runtime/cpu.c -w $SUB
for f in md scd bios disc vdp ui rpg guide skip font main_3ds; do job $f runtime/$f.c -Wall -Wno-misleading-indentation -Wno-format -Wno-format-truncation; done
for f in $G/*.c; do job info_$(basename $f .c) $f -Wall; done
if [ -n "$RC" ]; then for f in $RC/*.c; do x=""; case $f in *rcs_*) x="$SUB";; esac; job $(basename $f .c) $f -w $x; done; else job norecomp runtime/norecomp.c -w; fi
} > $O/jobs
[ ! -s $O/jobs ] || xargs -P 4 -L 1 arm-none-eabi-gcc $CF < $O/jobs
CXX="-std=gnu++14 -fno-exceptions -fno-rtti -w"
{ job audio runtime/audio.cpp $CXX; for f in opn adpcm ssg; do job ymfm_$f ext/ymfm/ymfm_$f.cpp $CXX; done; } > $O/jobs
[ ! -s $O/jobs ] || xargs -P 4 -L 1 arm-none-eabi-g++ $CF < $O/jobs
arm-none-eabi-g++ -specs=3dsx.specs -g $ARCH -Wl,--gc-sections -Wl,-Map,$O/$NAME.map $O/obj/*.o \
  -L$OPENDSP/lib -lopendsp -L$DEVKITPRO/libctru/lib -lcitro2d -lcitro3d -lctru -lm -o $O/$NAME.elf
[ -f $G/art/icon.png ] || { echo "no art in $G/art"; 3dsxtool $O/$NAME.elf $O/$NAME.3dsx; exit 0; }
bannertool makesmdh -s "$TITLE" -l "$TITLE" -p "$AUTHOR" -i $G/art/icon.png -o $O/icon.smdh >/dev/null
bannertool makebanner -i $G/art/banner.png -a ${CHIME:-platform/chime.wav} -o $O/banner.bnr >/dev/null
3dsxtool $O/$NAME.elf $O/$NAME.3dsx --smdh=$O/icon.smdh
sed -e "s/@TITLE@/${NAME:0:16}/" -e "s/@PRODUCT@/$PRODUCT/" -e "s/@UNIQUEID@/$UNIQUEID/" platform/template.rsf > $O/app.rsf
makerom -f cia -o $O/$NAME.cia -elf $O/$NAME.elf -rsf $O/app.rsf -icon $O/icon.smdh -banner $O/banner.bnr -exefslogo -target t
ls -la $O/$NAME.cia $O/$NAME.3dsx
