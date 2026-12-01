#!/bin/bash
# devdeploy.sh: (re)deploy the native media player to the UB820's /tmp (no reboot).
# Starts the LAN web remote on :8822, mounts the USB stick read-only at /tmp/usbro and mounts the NAS shares.
#   --persist  also store the verified files as the boot bundle in /work/ub820media (+ ub820boot.sh), so the
#              player loads itself at every boot (needs /conf/ub820media.autoload and the user-tweaks.sh line).
#              Only persist a set you want to keep: the bundle is what every later boot runs.
# Set UB820_HOST=<player-ip> and (optionally) UB820_KEY=<path to your ssh key>; P = the folder with the built files.
# The vcavsrv.* names below are patched copies of the player's own vcavsrv that you make locally from your own unit
# (see docs/NATIVE-PLAYER.md); they are not part of this repo. ffmpeg-music and ubm-black.mkv are built locally too
# (examples/player/ffmpeg/, docs/MUSIC-PLAYER.md). Missing files are skipped.
K="${UB820_KEY:+-i $UB820_KEY}"; D="root@${UB820_HOST:?set UB820_HOST=<player-ip>}"; P=${UB820_SRC:-$HOME/ub820-research/poc}
PERSIST=0; [ "$1" = --persist ] && PERSIST=1
FILES="ub820play ub820run.sh ub820keys ub820sub.sh subdump keyinj runlow homerestore subovl flipclear flipwin iosdprobe conscap semfix exmemread vcavsrv.lossless vcavsrv.ll_all vcavsrv.ll2_thd vcavsrv.ll2_ma vcavsrv.ll2_hr vcavsrv.ll2_core vcavsrv.v24 vcavoutmode.so vcavsrv.ll2_thd.24p vcavsrv.ll2_ma.24p vcavsrv.ll2_hr.24p vcavsrv.ll2_core.24p vcavsrv.ll_all.24p vcavsrv.m4 nasmount.sh nfsls mocaprobe mocmon mocpoll mocreport mocset fipset player_skeleton vtest.sh wifisteer wlpriv nlreg regdbgb wifigb.sh ub820music.sh ffmpeg-music ubm-black.mkv"
# 2026-11-30: vcavsrv.ll_thd/ll_ma/ll_hr/ll_core dropped: ub820run picks them only when both the ll2_ twin and ll_all
# are missing (both are in the bundle); vcavsrv.lossless stays (lossless gate + fallback). Old copies: rm by hand.
src(){ case $1 in ffmpeg) echo $HOME/ub820-media/ffmpeg-arm/install/bin/ffmpeg;; smbfs) echo $P/smbfs/smbfs;; media.cgi) echo $P/media.cgi;; *) echo $P/$1;; esac; }
dst(){ case $1 in media.cgi) echo /tmp/mediaweb/cgi-bin/media;; *) echo /tmp/$1;; esac; }
ALL=""; for f in $FILES ffmpeg smbfs media.cgi; do [ -f "$(src $f)" ] && ALL="$ALL $f"; done
# 2026-11-29: a full /tmp once turned pushes into 0-byte files (empty ub820run.sh). Check space first, verify after.
FREE=$(printf '/bin/busybox df -k /tmp | /bin/busybox tail -n 1\n' | ssh $K $D /bin/busybox ash -s 2>/dev/null | /usr/bin/awk '{print $4}')
[ -n "$FREE" ] && [ "$FREE" -lt 120000 ] && echo "devdeploy: WARNING: only ${FREE} KB free in the player's /tmp (pushes may truncate)" >&2
printf '/bin/busybox mkdir -p /tmp/mediaweb/cgi-bin /tmp/usbro\n' | ssh $K $D /bin/busybox ash -s
# push as X.new then mv, so a running script/binary is never rewritten in place
for f in $ALL; do ssh $K $D "/sbin/busybox dd of=$(dst $f).new bs=64k" < "$(src $f)" 2>/dev/null; done
{ for f in $ALL; do d=$(dst $f); echo "/bin/busybox chmod 755 $d.new && /bin/busybox mv -f $d.new $d"; done; } | ssh $K $D /bin/busybox ash -s
# verify every pushed file by md5 (local vs device)
MF=$(mktemp); for f in $ALL; do echo "$(md5sum < "$(src $f)" | cut -c1-32)  $f" >> $MF; done
BAD=$( { printf '/bin/busybox md5sum -c 2>&1 <<"EOF"\n'; while read -r m f; do echo "$m  $(dst $f)"; done < $MF; printf 'EOF\n'; } | ssh $K $D /bin/busybox ash -s 2>&1 | grep -v ': OK$')
[ -n "$BAD" ] && { echo "devdeploy: VERIFY FAILED:" >&2; echo "$BAD" >&2; } || echo "devdeploy: all pushed files verified (md5)" >&2
printf 'B=/bin/busybox
$B grep -q " /tmp/usbro " /proc/mounts || $B mount -o ro /dev/sda1 /tmp/usbro
$B pgrep -f "httpd -p 8822" >/dev/null || $B httpd -p 8822 -h /tmp/mediaweb
[ -r /conf/ub820media.conf ] && $B sh /tmp/nasmount.sh start
echo "deployed: $($B ls /tmp/usbro | $B wc -l) files on USB; web remote http://$($B ifconfig eth1 2>/dev/null | $B grep -o "inet addr:[0-9.]*" | $B cut -d: -f2):8822/cgi-bin/media"\n' | ssh $K $D /bin/busybox ash -s
if [ $PERSIST = 1 ]; then
  if [ -n "$BAD" ]; then echo "devdeploy: NOT persisting (verify failed)" >&2; rm -f $MF; exit 1; fi
  ssh $K $D "/sbin/busybox dd of=/tmp/ub820boot.sh.new bs=64k" < $HOME/ub820-media/ub820boot.sh 2>/dev/null
  BM=$(md5sum < $HOME/ub820-media/ub820boot.sh | cut -c1-32)
  # on the device: copy only the changed files from /tmp into the bundle (X.new + mv), re-verify, then swap MANIFEST
  { printf 'B=/bin/busybox; S=/work/ub820media; $B mkdir -p $S\n'
    printf 'FREE=$($B df -k /work | $B tail -n 1 | $B awk "{print \\$4}"); [ "$FREE" -lt 6000 ] && [ ! -f $S/MANIFEST ] && { echo "persist: only ${FREE} KB free in /work, abort"; exit 1; }\n'
    printf '[ "$($B md5sum /tmp/ub820boot.sh.new | $B cut -d" " -f1)" = %s ] || { echo "persist: ub820boot.sh push bad"; exit 1; }\n' "$BM"
    printf '$B chmod 755 /tmp/ub820boot.sh.new; $B mv -f /tmp/ub820boot.sh.new $S/ub820boot.sh\n'
    printf 'n=0; bad=0; : > $S/MANIFEST.new\nwhile read -r m f; do\n'
    printf '  src=/tmp/$f; [ "$f" = media.cgi ] && src=/tmp/mediaweb/cgi-bin/media\n'
    printf '  if [ -f $S/$f ] && [ "$($B md5sum $S/$f | $B cut -d" " -f1)" = "$m" ]; then :; else\n'
    printf '    $B cp $src $S/$f.new && $B mv -f $S/$f.new $S/$f; n=$((n+1)); fi\n'
    printf '  [ "$($B md5sum $S/$f | $B cut -d" " -f1)" = "$m" ] || { echo "persist: BAD $f"; bad=$((bad+1)); }\n'
    printf '  echo "$m  $f" >> $S/MANIFEST.new\ndone <<"EOF"\n'; cat $MF; printf 'EOF\n'
    printf '[ $bad = 0 ] && $B mv -f $S/MANIFEST.new $S/MANIFEST || echo "persist: MANIFEST not updated"\n'
    printf '$B sync; echo "persist: $n files updated, bad $bad; /work: $($B df -k /work | $B tail -n 1 | $B awk "{print \\$4}") KB free"\n'
  } | ssh $K $D /bin/busybox ash -s
fi
rm -f $MF
