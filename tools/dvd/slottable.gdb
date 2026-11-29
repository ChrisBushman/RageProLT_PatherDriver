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
set $T = *(int*)0x8a7ab0fc
printf "TABLE %x\n", $T
set $i = 0
while $i < 40
  printf "SLOT %d(+0x%x) %x\n", $i, $i*4, *(int*)($T + $i*4)
  info symbol *(int*)($T + $i*4)
  set $i = $i + 1
end
detach
quit
end
continue
