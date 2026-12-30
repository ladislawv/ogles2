# Working on ogles2

This is the handbook for picking the project up: where things stand, how to set up a build
machine, how to build and test, the conventions, and the traps that already cost time.

## Where things stand

The [development plan](docs/DEVELOPMENT_PLAN.md) is the project's single design and status
document. Read §1 (goals), §7 (runtime design), §8 (the shader pipeline), §9 (milestones) and
**§13 (status and next steps)** first. §13 ends with the ordered "Next" list; take work from
there. When something is done, decided or found, update the plan (the relevant section and
§13) in the same change, rather than writing a separate document.

M0 to M6 are complete (M6's optional rest aside), and M7 nearly: the library runs real GLES2
programs and compiles their shaders on the Amiga (`v3dglslc`, a resident compiler server the
library starts on demand), with framebuffer objects, 4x MSAA, sharing across contexts and
tasks, SDL2/SDL3 backends, gl4es, glmark2, and Quake III both through gl4es and with
ioquake3's GLES2 renderer directly (`ports/ioq3-gl2`). dEQP-GLES2's must-pass list passes
except the documented deviations, and the release archive (library, compiler, installer, SDK)
is built by `release/build_release.sh`. What is left (publishing the release; the test
station's large-reply stall, postponed) is in §13's "Next" list.
[`CLAUDE.md`](CLAUDE.md) has the short version for an AI agent.

This repository (`ogles2pi3`) adds the Raspberry Pi 3 and Zero 2 W (VideoCore IV, one chip) beside the Pi 4: its plan
and status are [`docs/PI3_PLAN.md`](docs/PI3_PLAN.md): §10 starts with where it stands and what
is next. The branch to work on is `main` (`ogles2pi3-beta` until 2026-12-30; `main_old` is the `main` before it, at
1.4-beta1): `git clone`, `git submodule update --init`. Testing with the Pi 3 card: "The Pi 3 card and the amigent station" below.

## Setting up a build machine

Ubuntu 24.04, natively or in WSL on Windows. The repository can live anywhere (also on a
Windows drive, `/mnt/c/...`); the build output goes to `~/ogles2-build-pi3` (in this
repository, `ogles2pi3`: `~/ogles2-build` is the `ogles2` checkout's, and the two must not
share a build directory; P7 of `docs/PI3_PLAN.md` returns to `~/ogles2-build`).

1. The packages listed in [`dev/host-setup/README.md`](dev/host-setup/README.md).
2. `bash dev/host-setup/build_tools.sh`: lha and vamos (minutes).
3. `bash dev/host-setup/build_toolchains.sh`: GCC 6.5.0b with clib2 and GCC 16.2, pinned to
   the tested commits (`dev/host-setup/toolchain-pins.txt`); a few hours.
4. `bash dev/host-setup/build_mesa.sh`, then
   `for p in tools/v3dglslc/patches/*.patch; do git -C ~/mesa-build/mesa apply "$p"; done`
   (the v3dglslc builds expect them in that tree), then the v3dglslc steps of the README's
   Building section, for the shader compiler (needed for anything that compiles GLSL,
   including the corpus and `make test-v3dp`). A tree set up before needs only the patches added
   since (0023 on 2026-12-15); then build both compilers again.
5. `bash dev/host-setup/build_vbcc.sh` if you work on the vbcc client side.
6. Optional: `bash dev/fetch_external.sh` puts the plan's reference sources (PiStorm3D,
   MiniGL glue, Mesa's V3D code, OS4 SDL and gl4es glue, glSnoop, Emu68) into `external/`.

## Building and host checks

```sh
make -j8              # library, import library, tests, commands
make amictl-test      # the test station's server and client, on the PC
make blake3-test      # ogles2's BLAKE3 against Mesa's (needs the Mesa sources)
make etc1-test        # ogles2's ETC1 decoder against Mesa's (the same)
make test-v3dp        # compiles the test shaders to .v3dp (needs v3dglslc)
make perf-mgl         # the MiniGL side of the speed comparison (needs MGL_SDK)
make gl4es            # gl4es for AmigaOS 3 and gears_gl4es (ports/gl4es/README.md)
bash ports/ioq3/build.sh       # Quake III on gl4es (after make gl4es): ~/ogles2-build-pi3/m68k/ioq3
bash ports/ioq3-gl2/build.sh   # Quake III with renderergl2 (after ports/ioq3): .../ioq3gl2
bash release/build_release.sh  # the release archives in ~/ogles2-build-pi3/release ("dist": also release/dist/; "sdl": the SDL archive too)
```

The release builder needs the shader compiler built both ways (`tools/v3dglslc/build_m68k.sh`
and `build_host.sh`, checked identical by `compare_v3dp.sh`): the m68k one ships as
`Libs/v3dglslc`, the host one compiles the examples' shaders. It builds the examples from the
SDK as assembled, with GCC and vbcc, so a broken SDK fails the build. The release's texts are
in `release/` (`ReadMe`, `Install-ogles2`, the autodoc `ogles2.doc`, the guide
`GettingStarted.txt`), its examples in `release/examples/`; keep `ogles2.doc` and the guide in
step with the library's tags, extensions and deviations. It makes three archives: `ogles2-<v>.lha`
(users), `ogles2-<v>-sdk.lha` (with `SDK/`) and `ogles2-<v>-sdk.zip` (`SDK/` alone, for
Windows). With `sdl` it also makes `ogles2-<v>-sdl.lha` and `-sdl.zip`: SDL2 and SDL3 built by
`ports/sdl2` and `ports/sdl3`, their headers, PiStorm3D's MiniGL SDK (`$PISTORM3D_SDK`), the
guide `docs/SDL.md` and the examples in `release/examples-sdl/` (built from the assembled SDK
and SDL archive together); it unpacks over the SDK archive. `release/dist/` holds the current ones, committed for those who work on Windows
without the build machine's output: refresh them with `build_release.sh dist` when a release
changes, not on every build (each refresh adds about 10 MB to the history).

The ports fetch their sources on first build, each at a pinned commit: gl4es and SDL2/SDL3
from GitHub (their `build.sh`), Quake III through `ports/ioq3/sources.sh` (Cowcat's AmigaOS 3
port with the PiStorm changes, github.com/ladislawv/ioq3-amiga, into `~/ioq3-amiga`;
upstream ioquake3 into `~/ioq3-upstream`). `IOQ3_SRC` and `IOQ3_UP_SRC` point them at trees
of your own instead. Changes to those sources are patches in `ports/ioq3*/patches/`.
The Quake III game data (`baseq3/pak*.pk3`, a retail copy) is only needed on the Amiga.

**Access:** the repositories are public (`ogles2`, `ogles2pi3`, `ogles3`, `ioq3-amiga`, `amictl`) but for
`amigent`, the Pi 3 station's fork; ask the owner to add you as a collaborator there, and to the
others to push. Git inside WSL then needs your GitHub login, which it can take from Git for
Windows' credential manager (one line, once):

```sh
git config --global credential.helper "/mnt/c/Program\ Files/Git/mingw64/bin/git-credential-manager.exe"
```

Newer Git for Windows installs it under `ucrt64/bin` instead of `mingw64/bin`.

Without it a clone of a private repository fails at once (the scripts never wait for a
password prompt): `could not clone ... needs git credentials in WSL`.

Every `make` also compiles the library to assembly and runs `tools/check_fpconv.py`, which
fails the build on a float-to-integer conversion GCC 6 has broken (see Traps).
`.github/workflows/host-checks.yml` runs the checks that need no Amiga toolchain on every push.

## Testing on the Amiga

There is no emulator for the GPU: everything that draws is tested on real hardware. Each test
is a **package**, `tests/a1200/<name>/`, with:

- `build.sh`, which fills the package directory (programs, libraries, data);
- `textfiles`, the scripts and texts copied with Amiga line ends (checked to be ASCII);
- `Run-*`, the AmigaDOS script: it adds the package's `libs/` to `LIBS:`, runs
  `Avail FLUSH`, sets `ENV:OGLES2/LogFile`, runs numbered steps (resumable with `FROM=`),
  and writes everything to `results/`;
- `ReadMe.txt` for whoever runs it, and `notes-template.txt` for their observations.

`bash tests/a1200/build_package.sh <name>` builds `tests/a1200/out/ogles2-<name>/` and its
`.lha`. Copy that to the Amiga and run it, or use the remote test station.

**Write tests a person can watch.** A visible test holds each state about a second, and the
Shell says beforehand what should appear (the step's `Echo`). Hidden tests draw into bitmaps
and check pixels. Every test ends by checking that the context returned its memory (the log
line `device: context freed, 0 bytes of GPU memory still in use`).

**Results** go to `tests/a1200/results/ogles2-<name>-<date>-<time>/` and are committed: the
plan cites them as evidence. Screenshots of the test machine's screen (`shots/`, `.png`,
`.jpg`) stay local: they show the owner's desktop (`.gitignore`).

**The release** is tested from its archive, unpacked on the Amiga with its LhA: once with
nothing installed (the examples run with `ogles2.library`, and `v3dglslc` if they need it, in
their drawer or its `libs/`: `OGLES2Open()` and the compiler look there when `LIBS:` has
none), and once installed with `Execute Install-ogles2 ALL` (the station cannot answer the
script's `Ask`s: its commands' input is empty, which answers no to each). §13 has the 1.3
run. `bash tests/a1200/beta_run.sh` does the first through amigent on either card and checks
the logs: every program linked from `Examples/shaders/`, nothing compiled (PI3_PLAN §10, 1.4-beta1).

**Making a release** (as 1.5, or a beta as 1.5-beta3, 22d7d60): commit the compiler's sources, build both compilers from that
commit (`build_m68k.sh`, `build_host.sh`; `build_release.sh` refuses others) and run `compare_vc4p.sh`,
`compare_v3dp.sh` and `v42_unchanged.sh check`; set `OGLES2_RELEASE` and the date in
`ogles2/ogles2_internal.h`; name the release in `README.md`, `release/ReadMe` (what is new, what was
tested), `GettingStarted.txt` and `Install-ogles2`; `bash release/build_release.sh dist sdl`; test the
archives on the Amiga; commit, tag (`git tag -a v<release>`), push, and make the GitHub release (a beta: a
pre-release) with the files of `release/dist/`. GitHub only with the owner's word for it.

### The remote test station

`tools/amictl` (the git submodule [ladislawv/amictl](https://github.com/ladislawv/amictl), shared
with ogles2 and ogles3: `git submodule update --init` after cloning) lets the PC upload a
package, run it, fetch its results and take screenshots,
so nobody has to copy files by hand.

1. Make `tools/amictl/station.local` from `station.local.example`: the Amiga's address, a
   token (`python3 tools/amictl/amictl.py gentoken /dev/stdout`) and the PC's address for the
   allow list. The file is in `.gitignore`: never commit it.
2. `bash tests/a1200/build_package.sh amictld-1` and install the package on the Amiga as its
   `ReadMe.txt` says (Roadshow needed; one line in `S:User-Startup`).
3. `python3 tools/amictl/amictl.py hello`, then for example
   `python3 tools/amictl/amictl.py runpkg tests/a1200/out/ogles2-m2-4 -t 400`.

The server accepts only the allowed addresses and the token, logs every command, and must
stay on the LAN (do not forward port 6800). Ask the machine's owner before rebooting it or
changing its system files.

### dEQP and the PC compile bridge

**No dEQP runs are made any more (the owner, 2026-12-30; PI3_PLAN PD13).** How it was run stays here for the record; the
bridge serves every other package too.

dEQP-GLES2's must-pass list runs on the Amiga as package `m7-1` (`tests/a1200/p2_deqp.sh`
runs it a group at a time, with a summary beside the last run of each group). Its programs'
shaders are compiled on the PC, not by the Amiga's `v3dglslc` (about 80 minutes a run instead
of hours): start `python3 tools/compile_bridge/compile_bridge.py` in WSL first (it runs the host
`v3dglslc SERVE`; `--check` tests it without the Amiga), and the script starts the package's
`v3dglslc-remote` on the station, which takes the compiler's port and forwards each request
(`NOFALLBACK`: nothing compiles on the Amiga). `PC=0` uses the Amiga's compiler instead.
The bridge uses port 6803 on the station: `ogles3`'s, which may run beside it, uses 6802.
Any other package can use the bridge the same way: `bash tests/a1200/bridge.sh start <package>`
before `amictl runpkg`, `bash tests/a1200/bridge.sh stop <job>` after (on the Pi 3 card every
program needs its VC4 variants compiled).

### The Pi 3 card and the amigent station

The Pi 3 (VideoCore IV) work in this repository (`ogles2pi3`) is tested on the same A1200 with
the Pi 3 card in the PiStorm; [`docs/PI3_PLAN.md`](docs/PI3_PLAN.md) §10 has where it stands
and the work queue. Swapping the card means rebooting the Amiga. With the Pi 3 card:

- **Network:** the Pi 3's Ethernet sits behind its USB hub, which Emu68 has no driver for, so
  the A1200 is on Wi-Fi (Emu68's `wifipi.device` in Roadshow), same address. A weak signal
  drops the link; so did the Amiga sending in large blocks: transfers go in 8 KB pieces
  (below). After a drop the screen may still say Online: a reset brings it back.
- **The station is amigent**, a fork of
  [akustikrausch/amigent](https://github.com/akustikrausch/amigent) in the private
  [ladislawv/amigent](https://github.com/ladislawv/amigent) (checked out in `C:\- CPP\amigent`,
  `upstream` the original): `amigentd` on port 6502, its command channels each in a process of
  their own, and `amigent-ctl`, amictl's command line on it (`amigent-ctl --help`). Set up:
  `python -m venv .venv` and `.venv/Scripts/pip install -e .` in the fork; `amiga/amigentd.c`
  builds with bebbo's gcc (`m68k-amigaos-gcc -std=gnu99 -O2 -mcpu=68020 -noixemul ... -lamiga`,
  no TLS) as well as vbcc. On the Amiga it lives in `Stuff:amigent/` (`amigentd`, a key file,
  `amigent.allow` with the PC's address, `amigent.log`) and starts from `S:User-Startup` (its
  block after amictld's). The PC's copy of the key: `~/.config/amigent/key-<address>`. Its
  docs: the fork's `docs/PROTOCOL.md` (ports, the `ALLOW` and `LOG` options, commands 40 to 42).
- **Running packages:** `bash tests/a1200/p5_run.sh <package>...` (Git Bash, or inside WSL with
  `amigent-ctl` from a venv at `~/amigent-venv`, no Python on Windows needed; the compile bridge,
  `tools/compile_bridge/compile_bridge.py`, running in WSL). Check that the bridge is yours: the
  newest connection to port 6803 takes the requests, with its own compiler, so a bridge left running
  on another PC gives old variants that look like bugs. `T:p5-remote.txt` on the Amiga logs each
  bridge's address; `BRIDGE_PORT=6804` with `compile_bridge.py --port 6804` gives a run its own port.
  It builds each package with the
  sync-logging library, puts a stand-in in place of every `v3dglslc` (the programs are compiled
  on the PC through `v3dglslc-remote`, started detached from `Stuff:amigent/bridge/`), assigns
  `OGLES2Cache:` to a drawer on the Amiga's disk, and runs `amigent-ctl runpkg` (only changed
  files uploaded; a line a minute while the script runs; results into `tests/a1200/results/`).
  `ARGS="KEY=VALUE ..."` passes script arguments (Quake III's whole timedemo: `ARGS="FRAMES=0"
  bash tests/a1200/p5_run.sh m6-5`), `TIMEOUT` the script's limit; `AMIGENT_RATE` (KB/s, 400)
  and `AMIGENT_PIECE` (KB, 8) shape transfers. `tests/a1200/p5_netprobe.py <package>` runs a
  package's steps one at a time and checks the link after each.
- **dEQP on the card:** `BRIDGE_PORT=6804 CHUNK=250 bash tests/a1200/p6_deqp.sh [group ...]` (groups
  longer than `CHUNK` run in parts, so a lost link costs one part; each part is retried), with
  `tests/a1200/p6_watch.sh` beside it: it starts `tools/netwatch` on the Amiga (pings this PC, resets
  the Amiga after two minutes without a reply; not in `S:User-Startup`, or a PC that is off would reset
  it every minute; a PC whose firewall answers no ping has it reset the Amiga two minutes after each start:
  `NETWATCH_PC=<the router>` then), and exits to report a reset (5) or a stall (3), so restart it each time.
  `touch tests/a1200/out/ogles2-m7-1.keep-bin` leaves the station's `bin/` unchecked (each upload
  otherwise reads its 36 MB back for the CRC) and keeps each run's compiled programs in RAM: in the
  package's `cache/` on disk they pile up and made a run three times slower. Delete
  `Stuff:amigent/work/ogles2-m7-1-oldcache` afterwards.
- **Why a program compiles at a draw:** the library logs each such compile ("variants for other
  draws, compiled"); `BRIDGE_PORT=6804 bash tests/a1200/p6_keydiff.sh <package>` runs a package with
  an empty cache, fetches its `.vc4p` (the link's variants) and `.vc4k` (the draws') and prints, with
  `tools/v3dglslc/test/vc4_keydiff.py`, the key fields each draw's variant differs in from the link's.
  That is how the compiler's stale sampler views were found (PI3_PLAN §10, 2026-11-07). After a change
  to `v3dglslc`'s VC4 side run `tools/v3dglslc/test/vc4_keys.py` (keys, hints, a file independent of
  the program before it) and `compare_vc4p.sh` (host and m68k output byte for byte).
- **Another machine:** the scripts' defaults are the first build machine's. From Git Bash,
  `OGLES2_WSL` names the WSL distribution (`wsl -l`; the default `Ubuntu-24.04`, on some machines
  `Ubuntu`); inside WSL nothing needs it. The station's address: `AMIGENT_HOST`, or
  `tools/amictl/station.local` (copied from a machine that has one; never committed). The SDL
  packages (m6-3, m6-4, m7-7, m7-8) need `PISTORM3D_SDK` where the PiStorm3D SDK is, or the build
  only says "build failed". The amigent fork's checkout and venv may be anywhere (`AMIGENT_CTL` the
  `amigent-ctl` to use). If WSL's git has no author set, commit from Windows git: a commit in WSL then
  fails while the files stay staged. Give the compile bridge a port of its own (`BRIDGE_PORT=6804`,
  `compile_bridge.py --port 6804`) when another PC may run one: the newest connection to a port takes
  the requests.
- **Traps:** amigentd has four command channels and a fifth pushes out the idlest: run one batch
  at a time (`p5_run.sh` takes a lock, `tests/a1200/out/p5_run.lock`) and keep long jobs
  detached. Killing the PC side of a run does not stop its command on the Amiga: two copies of a
  package's script in one drawer mixed their results and once looped until a reboot; use
  `amigent-ctl abort`, or reboot (`amigent-ctl reboot`), and `runpkg` refuses while the
  package's `runpkg.lock` is there. A killed run can also leave its `libs/` added to `LIBS:`
  (check `Assign LIBS: EXISTS`). amictld still starts at boot and is the fallback. The system
  disk (`CaffeineOS:`, PFS3) writes back later: a `reboot` right after copying a file there lost
  the copy (2026-12-05, VideoCore.card); wait 30 seconds first and check the CRC after the reboot.

### Probes

`ENV:OGLES2/Probe` holds letters, each a probe for the tests (they change what the library
does; never for applications): `context.c` lists them. Two serve the Pi 3 port: `V` logs how
many VC4 shader keys each program's draws need, `R` writes the keys themselves to
`T:ogles2-vc4keys/<hash>.keys`, which `tools/v3dglslc/test/vc4_corpus.sh` (`KEYS=<dir>`)
compiles a program's variants for.

### The speed comparison

`tests/perf` draws the same gears scene with ogles2 (`gears_gles2`) and with PiStorm3D 29.1's
MiniGL (`gears_mgl`); package `m4-2` runs both and prints frames per second. The MiniGL side
needs the `SDK/` directory and `minigl.library` of the PiStorm3D 29.1 release (Aminet
`util/libs/PiStorm3D.lha`), by default in `~/minigl-29.1/SDK` and `~/minigl-29.1/bin`
(`MGL_SDK`, `MGL_DIR`). Never run the two libraries at the same time: the package runs one
after the other with `Avail FLUSH` between.

### The corpus

`tests/corpus` runs unmodified GLES2 programs (es2gears, the OpenGL ES 2.0 Programming Guide
samples) for a fixed number of frames, captures a frame, and compares it with Mesa llvmpipe
rendering the same program on the PC. `build_corpus.sh` fetches the programs, builds both
sides, renders the references and compiles the shaders; package `m2-5` runs them on the
Amiga; `compare.py` compares. `CORPUS_FRAMES=0` runs a program live until Esc (package
`gears`). New programs go into the `PROGRAMS` list of `build_corpus.sh`. `programs/` holds our
own programs in the book's style, for what neither source covers (framebuffer objects); on the
PC, binding framebuffer 0 binds the object the capture reads (`host_hooks.h`).

## Conventions

- **C:** `gnu99` for the library and tests, `-Wall -Wextra` clean. The library is
  freestanding: no C library (`ogles2/runtime.c` has the few string functions it needs), exec
  and DOS directly, every allocation freed by the context that made it.
- **Comments** say why, and cite the plan (`plan 7.5`) or the Mesa function a piece of logic
  follows; the GLES 2.0 spec section for API rules. Match the density of the file you edit.
- **New entry points:** write `ogles2_glFoo(struct OGLES2Context *ctx, ...)` in any file of
  `LIB_SRC`; the generator finds it and replaces the stub. `gen/abi_order.txt` is
  append-only: never reorder or delete (retire an entry as `-name`). An extension's entry
  point also needs a `command <name>` line in `gen/api.txt`, and one run of
  `python3 gen/gen_ogles2.py --out <dir> --impl-dir ogles2 --append` to add it to the order.
- **GPU data** is written little-endian (`le32`/`LE32`); the 68k is big-endian.
- **Logging:** `ogles2_log()` for anything a tester or developer would need after the fact,
  once per cause for things that can repeat every frame.
- **Line ends:** LF everywhere (`.gitattributes`). Amiga scripts need it, and a `.v3dp`
  file is found by the hash of the exact shader bytes.
- **Commits:** a subject that says what changed, a body that says why; reference the plan
  section and the A1200 run that verified it.

## Traps

Each of these cost real time once.

- **A stale library in memory.** AmigaOS keeps an opened library resident; with plenty of
  RAM nothing expunges it, and `OpenLibrary` returns the old one even when `LIBS:` points at a
  new file. Every `Run-*` script runs `Avail FLUSH` first, and a log without the
  `ogles2.library ... init` line means the run used an old library.
- **GCC 6 drops `fintrz`.** bebbo's optimisation pass `e` deletes the truncation of
  float-to-int conversions, so `(int)255.5f` becomes 256. Everything is built with
  `-fbbb=abcfhilmnprsz0` and `check_fpconv.py` guards it.
- **`-lm881`, not `-lm`,** for clib2 programs built with `-m68881`: `-lm` silently links
  libnix's maths, which gives wrong results under clib2 (`sqrtf(2)` = 0).
- **`-fno-builtin`** for programs that call both `sinf` and `cosf`: GCC merges them into
  `cexpf`, which clib2 lacks.
- **GCC 16.1 miscompiles** (callee-saved registers not saved; `dev/spike-c/README.md`). Use
  GCC 16.2; after any toolchain update run `tools/v3dglslc/scan_asm.sh`.
- **FFS file names are at most 30 characters:** `.v3dp` files are named by the first 24
  hex digits of the hash.
- **Never use the Flip Y raster store:** it crashed the machine (M1 hardware probe Y).
- **Rebooting the Amiga does not reset the GPU.** Emu68 restarts the 68k side; the Raspberry
  Pi and its V3D keep running. A job the GPU never finished used to leave it stopped for every
  later program, across reboots. The library now resets the GPU after such a job and when it
  finds it stopped at device open (`device: GPU reset ...` in the log); if a GPU problem
  survives that, only switching the machine off clears it.
- **vamos has no FPU:** test FPU code (maths, float conversions) on the Amiga.
- **Paths with spaces** break unquoted shell commands; `build_corpus.sh` reaches the
  repository through a link for that reason.
- **Large screenshots over amictl sometimes stall** (an open issue in §13); smaller results
  come through.
- **Ports built with their own flags miss `-fbbb=abcfhilmnprsz0`** and get pass `e`'s rounding
  conversions (above): Quake III's renderergl2 packed colours of 1.0 as 0 (invisible
  sprites). Every port is built with the flag (`ports/ioq3*/build.sh` too).
- **PowerShell mangles `$`, `\` and quotes** in `wsl bash -c "..."`: write the commands to a
  script file and run `wsl -d Ubuntu-24.04 bash <file>` (the distribution's name as `wsl -l`
  lists it: plain `Ubuntu` on some machines).
- **Unstable memory looks like compiler bugs.** On a second build machine (2026-10-12) the
  toolchain and Mesa builds failed at random: internal compiler errors and assembler crashes in
  different files each run, a flipped bit in GCC's assembly output, a corrupt object. With the
  RAM's XMP/DOCP profile off (four DIMMs) the errors became rare but did not stop: a failure that
  does not repeat when the same step is run again is the machine, not the code. Check: compile
  one large file (Mesa's `nir_opt_algebraic.c`) 100 times, 16 at a time: every object must be
  byte-identical. A toolchain built on such a machine may miscompile quietly: `compare_v3dp.sh`
  and `scan_asm.sh` check it end to end.
- **Line ends:** Windows Python (and some editors) write CRLF into files that must be LF.
  Patches to ported sources are made against the clones the builds use (in WSL); a Windows
  checkout of the same repository has CRLF (git's `core.autocrlf`), and a patch made there
  does not apply. `ioq3-amiga` itself mixes CRLF and LF and is kept byte for byte.
- **Quake III keeps settings** in its home's `baseq3/q3config.cfg` from run to run (archived
  cvars): delete it before a comparison. A timedemo runs faster than real time, so its sound
  is garbled whatever the driver; judge sound by playing.
- **`Assign LIBS:` with nothing after it removes the assign**, it does not list it: the
  station lost its `LIBS:` that way once (2026-10-18). List with plain `Assign`; take a
  package's drawer out with `Assign LIBS: <drawer> REMOVE`.
- **Two GL programs at once** (a game left running and a test started) can hang the Amiga:
  check with `amictl.py run Status` before starting one.
- **An installed ogles2 overrides the packages'.** `Run-*` scripts add the package's `libs/`
  with `Assign LIBS: ... ADD`, which goes after the system's `Libs`: with
  `LIBS:ogles2.library` installed (the release's installer) every package runs that one, and
  with `LIBS:v3dglslc` installed the compiler is always there. Before running packages, check
  `List LIBS:ogles2#? LIBS:v3dglslc` on the station; uninstall (ReadMe, "Installing") to test
  a build, or leave `LIBS:` alone: programs opening it with `OGLES2Open` take the library in
  `libs/` beside them when it is the newer. So build the test library as 1.99 (a copy of the tree
  with `OGLES2_LIB_REVISION` 99, `make B=<own directory> EXTRA_CFLAGS=-DOGLES2_LOG_SYNC`) and run
  `LIB=<it> p5_run.sh ...`, which puts it there; the log's first line says 1.99.
- **The Pi 3's `GL_RENDERER` has "V3D" in it** ("VideoCore IV V3D 2.1"): a test that asks which Pi it
  runs on looks for "VideoCore IV" (`m6_vsync` took it for a Pi 4, 2026-12-15).
- **`vsync_probe` and `vsync_watch` only on the Pi 4 card** (packages `vsync-1`, `vsync-4`; `vsync-2` uses the
  probe too): they wait for the display scaler's frame counter at the Pi 4's place, with no limit.

## Licences

New code is MIT. Code that adapts PiStorm3D's or MiniGL's code is under the Hyperion MiniGL
Open Source License (it may only be built for AmigaOS, and all modifications must be
published): `v3dcore/` and the files `LICENSE` lists in section 1. Adapting such code into
another file moves that file to section 1: say so in its opening comment and in `LICENSE`. Keep
`client/` and the public headers free of it, so programs of any licence can link them. Keep
third-party notices in place (`licences/`, `v3dcore/PROVENANCE.md`), and do not commit code
whose licence does not allow redistribution (the corpus fetches such programs at build time
instead). See [`LICENSE`](LICENSE).
