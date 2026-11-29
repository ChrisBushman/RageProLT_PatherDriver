set confirm off
set pagination off
break ptrace
commands
silent
if $r3 == 31
return 0
end
continue
end
break *0x8a755aa8
commands
silent
printf "SINKPTR %x\n", *(int*)0x1530a100
set $S = *(int*)0x1530a100
printf "SINKVT %x\n", *(int*)$S
set $V = *(int*)$S
set $i = 0
while $i < 40
  printf "VT %d %x\n", $i, *(int*)($V + $i*4)
  set $i = $i + 1
end
printf "SINK2 %x\n", *(int*)0x1530a0e4
printf "OBJ_B %x %x %x\n", *(int*)(0x1530a0e4+0x10), *(int*)(0x1530a0e4+0x14), *(int*)(0x1530a0e4+0x18)
quit
end
continue
