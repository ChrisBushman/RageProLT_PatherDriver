#!/bin/sh
# on the MDD: stock_gdbrun_remote.sh SECS -- rig OFF (stock Apple bundle), DVDPlayTest under tgl-run (needed for video), gdb probe -> ${GLOG:-$HOME/gdb_stock.log}
T=${1:-240}
~/m0_rig.sh off
~/m0_rig.sh status
rm -f ~/menu.out ${GLOG:-$HOME/gdb_stock.log} ~/stock_gui.out
printf '/Volumes/CHRISTMAS_STORY_DISC2/VIDEO_TS\n%s\nDVDSTUB_DELAY=30\n' "$T" > ~/dvdtest.conf
nohup ~/rungui.sh ~/stock_gui.out `expr $T + 90` /Library/TGL/tgl-run /Users/sam/DVDPlayTest.app/Contents/MacOS/dvd_play_test > ~/stock_rungui.out 2>&1 &
i=0; PID=""
while [ -z "$PID" ] && [ $i -lt 60 ]; do sleep 1; PID=`ps -axww -o pid,command | awk '$2 ~ /MacOS\/dvd_play_test$/ {print $1}'`; i=$((i+1)); done
echo "app pid $PID"
gdb -batch -x ${GDBS:-$HOME/dpbp.gdb} -p $PID 2>&1 | perl -e 'use Time::HiRes qw(time); $|=1; while(<STDIN>){ my $t=time(); printf("%.3f %s", $t-int($t/10000)*10000, $_); }' > ${GLOG:-$HOME/gdb_stock.log} &
i=0; while [ $i -lt `expr $T + 60` ] && ! grep -q '^done' ~/menu.out 2>/dev/null; do sleep 2; i=`expr $i + 2`; done
rm -f ~/dvdtest.conf
for p in `ps -axww -o pid,command | grep "[g]db -batch" | awk '{print $1}'`; do kill $p; done
~/m0_rig.sh off
