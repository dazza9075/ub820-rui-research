#!/bin/busybox sh
# bdregion.sh - Blu-ray region override, RAM only (2026-12-12; findings/region-select.md 5d).
#
# apl_bdv (started per disc) reads the drive's region once and hands it to the disc as PSR20 (A=1 B=2 C=4) with three
# Thumb immediates in FUN_0004a5b8. A copy of apl_bdv in /tmp with those three bytes set to one value, bind-mounted over
# the original, makes every Blu-ray see that region whatever the drive says. Nothing is written to the drive or flash;
# a reboot undoes it. TV-proven: a B-locked disc plays with the drive on A. "All regions" (7) does NOT work (discs
# check for one value), so the choice is A, B or C.
#
# AUTO (U, 2026-12-12): a copy of apl_bdv with its one DT_NEEDED string "libsdl.so" (file offset 9000985) changed to
# "/tmp/s.so" (same length), bind-mounted the same way. /tmp/s.so -> bdauto.so, which itself needs libsdl.so, so every
# libsdl call passes through except SDL_GetRegionInfo: that one answers with the region the disc's own HDMV program
# accepts (bdauto.c). Log /tmp/bdauto.log. (A first try with an exec launcher bind-mounted over apl_bdv hung the disc
# swap: the eject never ended the session. This keeps the process exactly as the working A/B/C override.)
#
#   bdregion.sh apply        apply the saved choice (/conf/ub820.bdregion = A|B|C|U; absent = the drive's region)
#   bdregion.sh wait-apply   apply when no Blu-ray is playing (polls every 5 s for up to 30 min)
#   bdregion.sh status       one line: "saved=<A|B|C|drive> live=<A|B|C|drive> busy=<0|1>"
# Exit: 0 ok, 5 a Blu-ray is playing (apl_bdv running: the binary cannot be swapped), 6 mount/umount failed,
#       8 apl_bdv is not the build this patch was made for (refused, nothing changed).
B=/sbin/busybox
BIN=/usr2/dtvrec/bin/apl_bdv; F=/tmp/apl_bdv.rgn; FLAG=/conf/ub820.bdregion; ST=/tmp/bdregion.state
STOCK=ba7d7554134a60941fb5ee3289c3bdf7          # v17b apl_bdv (stock 1.82 + the region-free preset)
OFFS="239416 239548 239554"                       # file offsets of the three immediates (vaddr 0x4a738 0x4a7bc 0x4a7c2)

saved(){ v=$($B head -c 1 $FLAG 2>/dev/null); case "$v" in A|B|C) echo "$v" ;; U) echo auto ;; *) echo drive ;; esac; }
SO=/work/ub820media/bdauto.so
mounted(){ $B grep -q " $BIN " /proc/mounts; }
busy(){ $B pidof apl_bdv >/dev/null; }
live(){ if mounted; then $B cat $ST 2>/dev/null || echo "?"; else echo drive; fi; }
off(){ if mounted; then $B umount $BIN || return 6; fi
  $B rm -f $F; echo drive > $ST; echo "bdregion: off (the drive's region)"; }
auto(){ [ -f $SO ] || { echo "bdregion: $SO missing, refused"; return 8; }
  s=$($B md5sum $BIN | $B cut -d' ' -f1)
  [ "$s" = "$STOCK" ] || { echo "bdregion: apl_bdv md5 $s is not the expected build, refused"; return 8; }
  $B cp $BIN $F || return 6
  printf /tmp/s.so | $B dd of=$F bs=1 seek=9000985 count=9 conv=notrunc 2>/dev/null
  s=$($B md5sum $F | $B cut -d' ' -f1)
  [ "$s" = 4eb0ea34b236b151e1f0eaf2b679cd33 ] || { $B rm -f $F; echo "bdregion: AUTO copy md5 $s unexpected, refused"; return 8; }
  $B ln -sf $SO /tmp/s.so
  $B mount --bind $F $BIN || { $B rm -f $F; return 6; }
  echo auto > $ST; echo "bdregion: Blu-ray region AUTO live (each disc's own check decides; log /tmp/bdauto.log)"; }
apply(){ v=$(saved)
  if busy; then echo "bdregion: a Blu-ray is playing, not changed"; return 5; fi
  [ "$v" = "$(live)" ] && mounted && { echo "bdregion: $v already live"; return 0; }
  off || return 6
  [ "$v" = drive ] && return 0
  [ "$v" = auto ] && { auto; return $?; }
  case "$v" in A) n=1; want=8600c95bacbdab34a9e64b576183d6d2 ;; B) n=2; want=774da91c0bd85c1648b30038940ab503 ;;
               C) n=4; want=3c1ab89a0cb464f423126cd4c4e6e9f0 ;; esac
  s=$($B md5sum $BIN | $B cut -d' ' -f1)
  [ "$s" = "$STOCK" ] || { echo "bdregion: apl_bdv md5 $s is not the expected build, refused"; return 8; }
  $B cp $BIN $F || return 6
  for o in $OFFS; do printf "\\00$n" | $B dd of=$F bs=1 seek=$o count=1 conv=notrunc 2>/dev/null; done
  s=$($B md5sum $F | $B cut -d' ' -f1)
  [ "$s" = "$want" ] || { $B rm -f $F; echo "bdregion: patched copy md5 $s unexpected, refused"; return 8; }
  $B chmod 755 $F; $B mount --bind $F $BIN || { $B rm -f $F; return 6; }
  echo "$v" > $ST; echo "bdregion: Blu-ray region $v live (RAM only)"; }

case "$1" in
  apply) apply ;;
  wait-apply) i=0; while [ $i -lt 360 ]; do        # retry: apl_bdv can restart right after an eject
      if ! busy; then apply; r=$?; [ $r -ne 5 ] && exit $r; fi; $B sleep 5; i=$((i+1)); done; exit 5 ;;
  status) echo "saved=$(saved) live=$(live) busy=$(busy && echo 1 || echo 0)" ;;
  *) echo "usage: bdregion.sh apply|wait-apply|status"; exit 4 ;;
esac
