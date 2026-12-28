ogles2 perf-1
=============

What this is
------------
ogles2.library's CPU time, call by call, with two builds of the library in
turn: A (in bin/a/libs, the one to compare with) and B (in bin/b/libs). The
programs are the same.
  drawbench   the calls a game makes most, a scene of 400 meshes, a frame of
              Quake III by its counts
  apibench    every other call: uploads in each format, reads, copies, buffers
  texfirst    the first draw with a new texture
  meshfirst   the first draw from new buffers
They draw into a hidden 128x128 picture: nothing to see, and the GPU's work
does not count.

How to run
----------
    CD <where you copied it>/ogles2-perf-1
    Execute Run-Perf

Three rounds, A and B alternating. The results are in results/, a file a
program, library and round; tools/perf/abcmp.py prints them side by side.
Each file's first line names the library that ran.
