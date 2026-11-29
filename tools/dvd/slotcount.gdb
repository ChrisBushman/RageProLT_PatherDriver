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
set $tot = 0
set $c2 = 0
set $c3 = 0
set $c4 = 0
set $c5 = 0
set $c6 = 0
set $c7 = 0
set $c8 = 0
set $c9 = 0
set $c10 = 0
set $c12 = 0
set $c13 = 0
set $c14 = 0
set $c15 = 0
set $c16 = 0
set $c17 = 0
set $c18 = 0
set $c19 = 0
set $c20 = 0
set $c21 = 0
set $c22 = 0
set $c23 = 0
set $c24 = 0
set $c25 = 0
set $c26 = 0
set $c28 = 0
set $c29 = 0
break *0x8f001868
set $b2 = $bpnum
disable $b2
commands $b2
silent
set $c2 = $c2 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f001e7c
set $b3 = $bpnum
disable $b3
commands $b3
silent
set $c3 = $c3 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0021b8
set $b4 = $bpnum
disable $b4
commands $b4
silent
set $c4 = $c4 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0021cc
set $b5 = $bpnum
disable $b5
commands $b5
silent
set $c5 = $c5 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0021e0
set $b6 = $bpnum
disable $b6
commands $b6
silent
set $c6 = $c6 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0021f4
set $b7 = $bpnum
disable $b7
commands $b7
silent
set $c7 = $c7 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f003454
set $b8 = $bpnum
disable $b8
commands $b8
silent
set $c8 = $c8 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f002208
set $b9 = $bpnum
disable $b9
commands $b9
silent
set $c9 = $c9 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0030e0
set $b10 = $bpnum
disable $b10
commands $b10
silent
set $c10 = $c10 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0022a0
set $b12 = $bpnum
disable $b12
commands $b12
silent
set $c12 = $c12 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0022b4
set $b13 = $bpnum
disable $b13
commands $b13
silent
set $c13 = $c13 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f00234c
set $b14 = $bpnum
disable $b14
commands $b14
silent
set $c14 = $c14 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0023f8
set $b15 = $bpnum
disable $b15
commands $b15
silent
set $c15 = $c15 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f003468
set $b16 = $bpnum
disable $b16
commands $b16
silent
set $c16 = $c16 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f00347c
set $b17 = $bpnum
disable $b17
commands $b17
silent
set $c17 = $c17 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f002490
set $b18 = $bpnum
disable $b18
commands $b18
silent
set $c18 = $c18 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0025c0
set $b19 = $bpnum
disable $b19
commands $b19
silent
set $c19 = $c19 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0025d4
set $b20 = $bpnum
disable $b20
commands $b20
silent
set $c20 = $c20 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0023e4
set $b21 = $bpnum
disable $b21
commands $b21
silent
set $c21 = $c21 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f002528
set $b22 = $bpnum
disable $b22
commands $b22
silent
set $c22 = $c22 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f00334c
set $b23 = $bpnum
disable $b23
commands $b23
silent
set $c23 = $c23 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f0033e8
set $b24 = $bpnum
disable $b24
commands $b24
silent
set $c24 = $c24 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f00340c
set $b25 = $bpnum
disable $b25
commands $b25
silent
set $c25 = $c25 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f003430
set $b26 = $bpnum
disable $b26
commands $b26
silent
set $c26 = $c26 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f002014
set $b28 = $bpnum
disable $b28
commands $b28
silent
set $c28 = $c28 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8f002038
set $b29 = $bpnum
disable $b29
commands $b29
silent
set $c29 = $c29 + 1
set $tot = $tot + 1
if $tot > 500
printf "COUNT slot=2 n=%d\n", $c2
printf "COUNT slot=3 n=%d\n", $c3
printf "COUNT slot=4 n=%d\n", $c4
printf "COUNT slot=5 n=%d\n", $c5
printf "COUNT slot=6 n=%d\n", $c6
printf "COUNT slot=7 n=%d\n", $c7
printf "COUNT slot=8 n=%d\n", $c8
printf "COUNT slot=9 n=%d\n", $c9
printf "COUNT slot=10 n=%d\n", $c10
printf "COUNT slot=12 n=%d\n", $c12
printf "COUNT slot=13 n=%d\n", $c13
printf "COUNT slot=14 n=%d\n", $c14
printf "COUNT slot=15 n=%d\n", $c15
printf "COUNT slot=16 n=%d\n", $c16
printf "COUNT slot=17 n=%d\n", $c17
printf "COUNT slot=18 n=%d\n", $c18
printf "COUNT slot=19 n=%d\n", $c19
printf "COUNT slot=20 n=%d\n", $c20
printf "COUNT slot=21 n=%d\n", $c21
printf "COUNT slot=22 n=%d\n", $c22
printf "COUNT slot=23 n=%d\n", $c23
printf "COUNT slot=24 n=%d\n", $c24
printf "COUNT slot=25 n=%d\n", $c25
printf "COUNT slot=26 n=%d\n", $c26
printf "COUNT slot=28 n=%d\n", $c28
printf "COUNT slot=29 n=%d\n", $c29
detach
quit
end
continue
end
break *0x8a755aa8
commands
silent
enable $b2
enable $b3
enable $b4
enable $b5
enable $b6
enable $b7
enable $b8
enable $b9
enable $b10
enable $b12
enable $b13
enable $b14
enable $b15
enable $b16
enable $b17
enable $b18
enable $b19
enable $b20
enable $b21
enable $b22
enable $b23
enable $b24
enable $b25
enable $b26
enable $b28
enable $b29
continue
end
continue
