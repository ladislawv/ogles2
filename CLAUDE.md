# ogles2: notes for Claude

OpenGL ES 2.0 for AmigaOS 3 on the PiStorm's GPU under Emu68: V3D 4.2 (Raspberry Pi 4) and VideoCore IV (Pi 3, Zero 2 W).

**Read first:** [`CONTRIBUTING.md`](CONTRIBUTING.md) (the handbook: build machine, building,
testing on the Amiga, conventions, traps) and [`docs/DEVELOPMENT_PLAN.md`](docs/DEVELOPMENT_PLAN.md)
§13 (status; its "Next" list is the work queue). This repository (`ogles2pi3`) adds the
Raspberry Pi 3 and Zero 2 W (VideoCore IV, the same chip) to `ogles2`: one `ogles2.library` and one `v3dglslc` for the Pi 4
(V3D 4.2) and the Pi 3. For that work read [`docs/PI3_PLAN.md`](docs/PI3_PLAN.md) first; its §10
is the work queue, and starts with where it stands and what is next. Work on branch
**`main`** (`ogles2pi3-beta` until 2026-12-30; `main_old` is the `main` before it, no work goes there);
the release is 1.5. `ogles2`'s `main` is a copy of this
one since 2026-12-30 (1.5; its own old `main`, 1.3.3, is `main_old` there); later work is pushed to `ogles2` only when the
owner says so. The Pi 4 must keep
behaving as release 1.3.3 (PI3_PLAN §5.1).

## Build machine

Ubuntu 24.04, on Windows inside WSL; everything builds there, the repository may live on a
Windows drive (`/mnt/c/...`), output goes to `~/ogles2-build-pi3` (this repository's own root,
never `~/ogles2-build`, which the `ogles2` checkout builds into; PI3_PLAN §10); the release archive is built
by `bash release/build_release.sh` (CONTRIBUTING.md, "Building"; `sdl` adds the SDL archive); `... dist` also refreshes the
committed archives in `release/dist/` (only when a release changes: ~10 MB of history each). Set it up with the scripts in
[`dev/host-setup/`](dev/host-setup/README.md) in the order its README gives (the toolchains
take hours). Ports fetch their own sources at pinned commits on first build (gl4es, SDL2/3,
Quake III: `ports/ioq3/sources.sh`). The repositories are public but for `amigent`, the Pi 3
station's fork: git in WSL needs credentials for it and for pushing (CONTRIBUTING.md, "Access").
After pulling, apply any new `tools/v3dglslc/patches/` to the Mesa tree and rebuild both compilers.

## Rules

- When something is done, decided or found, update the plan (the relevant section and §13)
  in the same change; do not write separate documents.
- No dEQP runs any more, not for a release either (the owner, 2026-12-30; PI3_PLAN PD13).
- Commit only when asked; the commit message ends with the agent attribution line.
- Never commit `tools/amictl/station.local` (the test station's token) or screenshots.
- Tests on the A1200 run through `tools/amictl` (`runpkg` a package from
  `tests/a1200/<name>`); visible tests show each state about a second; benchmarks run short.
  With the Pi 3 card they run through the amigent fork (`C:\- CPP\amigent`, private
  `ladislawv/amigent`, port 6502): `bash tests/a1200/p5_run.sh <package>...` with the compile
  bridge running in WSL (CONTRIBUTING.md, "The Pi 3 card and the amigent station").
- Never commit the amigent key (`~/.config/amigent/key-*`, `Stuff:amigent/amigent.key`).
- Before rebooting the Amiga or changing its system files, ask the user.
- Do not modify sources outside this repository (the Quake III trees are clones made by
  `ports/ioq3/sources.sh`; changes to them are patches in `ports/ioq3*/patches/`).

## Traps that cost time (more in CONTRIBUTING.md)

- PowerShell mangles `$`, `\` and quotes passed to `wsl bash -c`: write a script file and
  run `wsl -d Ubuntu-24.04 bash <script>` (the name `wsl -l` lists; on some machines `Ubuntu`).
- Windows Python writes CRLF; files here are LF (`.gitattributes`). Make patches to the
  ported sources against the clones the builds use (`~/ioq3-upstream`, `~/ioq3-amiga`, in
  WSL), not against a Windows checkout: git on Windows turns LF into CRLF there.
- An ogles2.library already in memory stays there: test scripts run `Avail FLUSH` first.
- An ogles2 installed in the Amiga's `LIBS:` (by the release's `Install-ogles2`) wins over a
  package's `libs/` unless the package's has a higher version.revision (`OGLES2Open`, since
  2026-11-08; programs linked before keep the old order): at the same version (a rebuilt 1.4)
  the installed one runs. Check `List LIBS:ogles2#? LIBS:v3dglslc` before tests.
  The station cannot answer the installer's questions: `Execute Install-ogles2 ALL`.
- Quake III keeps settings in `home/baseq3/q3config.cfg` between runs: delete it for a clean
  comparison. A timedemo's sound is garbled by nature (it runs faster than real time).
- Never run `vsync_probe` or `vsync_watch` (packages `vsync-1`, `vsync-4`) on the Pi 3 card: they wait
  for the Pi 4's display counter and may never return.
- The Pi 3 card's station (amigentd): one batch at a time (four command channels, a fifth
  pushes one out); a run killed on the PC keeps running on the Amiga (`amigent-ctl abort` or
  reboot); transfers in 8 KB pieces (larger ones dropped the Wi-Fi link); a run started with a
  plain `&` in a tool call outlives it: start batches as background tasks and watch their log.
- Shell heredocs eat backslashes (`\a`, `\n` in Python strings, Windows paths): edit files with
  the editor, or write scripts to a file first.
