set confirm off
set pagination off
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
printf "BP SPU_ringwrite this=%x r4=%x r5=%x\n", $r3, $r4, $r5
continue
end
continue
