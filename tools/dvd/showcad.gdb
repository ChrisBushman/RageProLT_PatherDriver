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
break *0x8a73c804
commands
silent
printf "SHOW\n"
continue
end
break *0x8a73c8ec
commands
silent
printf "DEC\n"
continue
end
continue
