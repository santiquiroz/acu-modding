# Contract: deploy of the DLSS-NR bridge with ACUUpscale

`tools/build-upscale.ps1 -Deploy` must leave the game ready to run DLSS-NR with no manual step: the bridge DLL in
`plugins\ACUUpscale-nr\` and the network data in `%LOCALAPPDATA%\acu-modding\nr\inst\dlssnr-amd\`.

Do not run builds, the game or git commit: the orchestrator does. You may run `python -I tools/nr/test_nr_tools.py`
style checks only if your sandbox allows it; otherwise just write the code.

## Read first (all under C:\personal\acu-modding)

- `tools/nr/build_nr_bridge.py`: builds `build/x64/Release/acu_nr_bridge.dll` with MinGW (`UPSTREAM`, `prepare_env()`).
- `tools/nr/nrvk-host.patch`: adds `extra_extensions`, `timeline_semaphore`, `want_luid`/`luid` to `nrvk::Context`
  in `third_party/DLSSNR-RDNA3/linux/src/core/nrvk.hpp`. The bridge does not compile without it. The clone is
  gitignored, so a fresh clone lacks it. `tools/nr/nrvk-pipe-dump.patch` (diagnostics) applies on top of it.
- `tools/build-upscale.ps1`: the `-Deploy` block at the end.
- `tools/nr/test_nr_tools.py`: plain `def test_*` functions run by `python test_nr_tools.py` (look at its bottom);
  add tests in the same style.

## 1. tools/nr/build_nr_bridge.py: apply the host patch when missing

- Pure function `needs_host_patch(nrvk_text: str) -> bool`: True when the text lacks `bool want_luid`.
- Before compiling: read nrvk.hpp; if `needs_host_patch`, run `git -C <UPSTREAM> apply <repo>/tools/nr/nrvk-host.patch`
  with env `GIT_CEILING_DIRECTORIES=<parent of UPSTREAM>` (without it git resolved the outer repo once and the apply
  did nothing). Re-read; if still missing, print why and exit 1. Print `nrvk host patch: applied` or `already applied`.

## 2. tools/nr/install_nr.py (new, stdlib only)

`install_nr.py [--dest DIR] [--weights FILE] [--network DIR]`, defaults:
- dest `%LOCALAPPDATA%\acu-modding\nr\inst`
- weights `%LOCALAPPDATA%\acu-modding\nr\ht\dlssnr.bin`
- network `<repo>/third_party/DLSSNR-RDNA3/build/win-rdna3/network`

Behaviour (idempotent; a second run changes nothing and says so):
- Missing weights or network dir: print a one-line reason and exit 1 (callers treat that as "NR not available").
- Mirror network dir recursively into `DEST/dlssnr-amd/shaders` (it holds `temporal/` too): copy files whose size or
  mtime differ (`shutil.copy2`), leave identical ones, never delete extra files.
- `DEST/dlssnr-amd/dlssnr.bin`: if it exists with the same size and `os.path.samefile` or same size+mtime, keep it;
  else replace it with `os.link(weights, ...)`, falling back to `shutil.copy2` when linking fails (other volume).
- Never touch `DEST/dlssnr-amd/pipeline.cache` (the runtime's warm driver cache).
- Final line: `NR data: <dest> (<n> copied, <m> unchanged, weights linked|copied|unchanged)`.
- Small functions, each named for what it does; `main()` only parses args and calls them.

## 3. tools/build-upscale.ps1, inside `if ($Deploy)` after the FidelityFX loop

```
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
```
- Run `& $py -I "$root\tools\nr\build_nr_bridge.py"`; on success copy `$root\build\x64\Release\acu_nr_bridge.dll` to
  `Join-Path $plugins 'ACUUpscale-nr'` (create it; subfolder for the same loader reason as FidelityFX) and
  `Write-Output "DEPLOYED ...\acu_nr_bridge.dll"`.
- Then `& $py -I "$root\tools\nr\install_nr.py"` and pass its last line through with `Write-Output`.
- A failure of either one is `Write-Warning "...: Neural Rendering no va a cargar"`, never a throw: FSR and frame
  generation work without NR.
- Remove a stale `acu_nr_bridge.dll` directly in `$plugins` if present (as the FidelityFX loop does).

## 4. tests in tools/nr/test_nr_tools.py

- `needs_host_patch`: True for the upstream text without the member, False with `    bool want_luid = false;`.
- `install_nr` on `tempfile` dirs: first run copies the network tree (with a `temporal/` file) and links or copies the
  weights; second run reports 0 copied; a pre-existing `pipeline.cache` survives byte-identical; missing weights exits 1.

## Report

Files changed; anything you could not satisfy.
