#!/bin/sh
# on the MDD: gdbrun_remote.sh SECS  -- rig on, launch DVDPlayTest.app (delayed start), attach gdb with print-and-continue breakpoints, timestamps -> ${GLOG:-$HOME/gdb_bp.log}
T=${1:-240}
~/m0_rig.sh on
rm -f ~/dvdstub.log ~/menu.out ${GLOG:-$HOME/gdb_bp.log}
printf '/Volumes/CHRISTMAS_STORY_DISC2/VIDEO_TS\n%s\nDVDSTUB_TS=1\nDVDSTUB_DELAY=30\n%s\n' "$T" "$2" > ~/dvdtest.conf
open ~/DVDPlayTest.app
i=0; PID=""
while [ -z "$PID" ] && [ $i -lt 30 ]; do sleep 1; PID=`ps -axww -o pid,command | grep "[D]VDPlayTest.app/Contents/MacOS" | awk '{print $1}'`; i=$((i+1)); done
echo "app pid $PID"
gdb -batch -x ${GDBS:-$HOME/dpbp.gdb} -p $PID 2>&1 | perl -e 'use Time::HiRes qw(time); $|=1; while(<STDIN>){ my $t=time(); printf("%.3f %s", $t-int($t/10000)*10000, $_); }' > ${GLOG:-$HOME/gdb_bp.log} &
i=0; while [ $i -lt `expr $T + 60` ] && ! grep -q '^done' ~/menu.out 2>/dev/null; do sleep 2; i=`expr $i + 2`; done
rm -f ~/dvdtest.conf
for p in `ps -axww -o pid,command | grep "[g]db -batch" | awk '{print $1}'`; do kill $p; done
~/m0_rig.sh off
