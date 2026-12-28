ogles2 M10 run 2
================

What this is
------------
The library's loops for the CPU by themselves, compared with plain ones for
every address, length and layout, and timed: block copies and clears,
vertices and indices, texels. They are the library's own source files built into
the tests, so no library is opened and no OpenGL ES used.

Nothing appears on the screen; it takes less than a minute.

How to run by hand
------------------
Open a Shell and type:
    CD <where you copied it>/ogles2-m10-2
    Execute Run-M1
and send me the whole results directory.

Contents
--------
Run-M1               the test script
bin/memcheck         memcpy, memmove, memset, memcmp (ogles2/runtime.c)
bin/convbench        vertex arrays and indices (ogles2/convert.c)
bin/texelcheck       rows of texels (ogles2/texels.c)
notes-template.txt   copied to results/notes.txt at the end
