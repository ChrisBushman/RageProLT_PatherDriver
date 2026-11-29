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
break *0x8a72b920
commands
silent
printf "PRES pic=%x r4=%d r5=%d\n", $r3, $r4, $r5
continue
end
continue
