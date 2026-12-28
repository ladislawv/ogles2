ogles2 M11 run 1
================

What this is
------------
A test of the extensions the library has had since 1.5: each one's
functions, what they draw, and their errors.

Nothing appears on the screen; it takes a few seconds.

How to run by hand
------------------
1. Open a Shell and type:
       CD <where you copied it>/ogles2-m11-1
       Execute Run-M1
2. If the machine had to be rebooted in the middle, look which "step" lines
   results/00-progress.txt has and go on with the next one:
       Execute Run-M1 FROM 2
3. Send me the whole results directory.

Contents
--------
Run-M1               the test script
bin/m11_ext          the test: PASS and FAIL lines
bin/libs/, libs/     the library
bin/OGLES2Log        shows a running library's log
notes-template.txt   copied to results/notes.txt at the end
