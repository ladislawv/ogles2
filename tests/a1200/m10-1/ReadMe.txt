ogles2 M10 run 1
================

What this is
------------
A test of what a draw reads after a change: buffers, indices, textures and
states changed between draws, by every way OpenGL ES 2.0 has, some at
random, the picture compared with what it must be. The library keeps
converted copies from draw to draw; this looks for one kept too long.

Nothing appears on the screen; it takes a minute or two.

How to run by hand
------------------
1. Open a Shell and type:
       CD <where you copied it>/ogles2-m10-1
       Execute Run-M1
2. If the machine had to be rebooted in the middle, look which "step" lines
   results/00-progress.txt has and go on with the next one:
       Execute Run-M1 FROM 3
3. Send me the whole results directory.

Contents
--------
Run-M1               the test script
bin/m10_change       the test: PASS and FAIL lines
bin/libs/, libs/     the library
bin/OGLES2Log        shows a running library's log
notes-template.txt   copied to results/notes.txt at the end
