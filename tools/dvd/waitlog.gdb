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
set $cnt = 0
break *0x8a71ff74
set $bpA = $bpnum
disable $bpA
commands $bpA
silent
set $cnt = $cnt + 1
printf "WAIT fiber=%x ev=%x timeout=%d lr=%x\n", *(int*)0x8a7a41c4, $r3, $r4, $lr
if $cnt > 700
disable $bpA
disable $bpB
end
continue
end
break *0x8a71f7d0
set $bpB = $bpnum
disable $bpB
commands $bpB
silent
set $cnt = $cnt + 1
printf "YIELD fiber=%x ticks=%d lr=%x\n", $r3, $r4, $lr
continue
end
break *0x8a755aa8
commands
silent
printf "ARMED ringwrite\n"
enable $bpA
enable $bpB
continue
end
continue
