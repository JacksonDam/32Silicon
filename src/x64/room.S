// The first addresses above 4 GB, kept free for programs that cannot be moved.
.zerofill __PROGRAM,__room,_x64_room,0x60000000,14
.no_dead_strip _x64_room
.subsections_via_symbols
