set confirm off
set pagination off
define fibdump
printf "--- SCHED DUMP cur=%x\n", *(int*)0x8a7a41c4
set $base = *(int*)0x8a7a41c8
set $q = 0
while $q < 5
  set $h = *(int*)($base + $q*4)
  printf "queue %d head=%x\n", $q, $h
  if $h != 0
    set $f = $h
    set $n = 0
    while $n < 12
      printf "  fiber %x prio=%d state=%d name=", $f, *(int*)($f+0x20), *(int*)($f+0x38)
      x/s *(int*)($f+0x3c)
      set $f = *(int*)($f+0x14)
      set $n = $n + 1
      if $f == $h
        set $n = 99
      end
    end
  end
  set $q = $q + 1
end
set $s = *(int*)0x8a7a41cc
set $n = 0
while $s != 0 && $n < 12
  printf "  SLEEP fiber %x prio=%d state=%d wake=%d name=", $s, *(int*)($s+0x20), *(int*)($s+0x38), *(int*)($s+0x24)
  x/s *(int*)($s+0x3c)
  set $s = *(int*)($s+0x18)
  set $n = $n + 1
end
end
break ptrace
commands
silent
printf "ptrace req=%d\n", $r3
if $r3 == 31
printf "  PT_DENY_ATTACH skipped (return 0)\n"
return 0
end
continue
end
break syscall
commands
silent
if $r3 == 26
printf "syscall ptrace req=%d\n", $r4
if $r4 == 31
set $r4 = 99
printf "  PT_DENY_ATTACH (syscall) neutralised\n"
end
end
continue
end
break *0x8a72190c
commands
silent
printf "BP StartPlaying player=%x r4=%x r5=%x\n", $r3, $r4, $r5
continue
end
break *0x8a721ce0
commands
silent
printf "BP PlayerResume player=%x r4=%x\n", $r3, $r4
continue
end
break *0x8a755938
commands
silent
printf "BP SPU_Start this=%x\n", $r3
continue
end
break *0x8a7559d0
commands
silent
printf "BP SPU_Resume this=%x\n", $r3
continue
end
break *0x8a7559e0
commands
silent
printf "BP SPU_Pause this=%x\n", $r3
continue
end
break *0x8a75f648
commands
silent
printf "BP SPUDecoder_Run this=%x\n", $r3
continue
end
break *0x8a7588a8
commands
silent
fibdump
printf "BP SPImage_ctor (slot alloc / ClearSP) this=%x\n", $r3
continue
end
break *0x8a729928
commands
silent
printf "BP Flush stream=%x this=%x\n", $r4, $r3
continue
end
break *0x8a75fddc
commands
silent
printf "BP SPUDecoder_Start this=%x\n", $r3
continue
end
break *0x8a7215b0
commands
silent
printf "BP SetStreamIds this=%x r4=%x r5=%x r6=%x r7=%x r8=%x r9=%x\n", $r3, $r4, $r5, $r6, $r7, $r8, $r9
continue
end
break *0x8a755aa8
commands
silent
fibdump
if $armed == 0
set $armed = 1
set $cnt = 0
enable $bpA
enable $bpB
enable $bpC
end
printf "BP SPU_ringwrite this=%x r4=%x r5=%x\n", $r3, $r4, $r5
continue
end
set $armed = 0
set $cnt = 0
set $armed = 0
set $pc2 = 0
break *0x8a71f8a8
set $bpA = $bpnum
disable $bpA
commands $bpA
silent
set $pc2 = $pc2 + 1
printf "SETPRIO fiber=%x prio=%d lr=%x\n", $r3, $r4, $lr
if $pc2 > 300
disable $bpA
disable $bpB
disable $bpC
end
continue
end
break *0x8a723f44
set $bpB = $bpnum
disable $bpB
commands $bpB
silent
printf "LEVEL=%d mode=%d\n", $r3, *(int*)($r30+0xf4)
continue
end
break *0x8a723f5c
set $bpC = $bpnum
disable $bpC
commands $bpC
silent
printf "DURMS=%d\n", $r3
continue
end
continue
