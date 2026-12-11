init
set t0 [ms]
halt
set t1 [ms]
mww 0x6000A004 0x40000000
set hi [read_memory 0x6000A040 32 1]
set lo [read_memory 0x6000A044 32 1]
set op [read_memory 0x6000A004 32 1]
resume
set t2 [ms]
echo "CLOCK t0=$t0 t1=$t1 t2=$t2 hi=$hi lo=$lo op=$op"
shutdown
