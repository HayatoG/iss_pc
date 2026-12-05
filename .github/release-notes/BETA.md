## Beta overview

**inFAMOUS Second Son + First Light for PC · built on HayatoG's iss_pc · experimental beta for community testing, not a stable release.**

Compared with **Sunny's Beta 2026.11.24** (`beta-2026.11.24-161f2b9`, commit `161f2b929adb`, the last public beta), this build adds a large Renderer V2 performance and memory milestone, fixes for the closed intro hatch, flickering smoke and unlit Black City, a **Benchmark PC** menu, the complete **174-asset keyboard / mouse / matte Xbox button artwork** (on by default for everyone), Second Son painted and First Light neon graffiti prompts, restored built-in mods, and stronger update, save and rollback protection. Features that the 11-24 beta already had (console-style launcher, controller navigation, trophy overview, in-game overlay, First Light support, automatic updates) are not repeated as new; where they were improved it says so.

## Major highlights

- **About 2.6 GB less video memory and 1.9 GB less RAM** in the night-lighting path (Lean Lighting Memory), with identical lighting and unchanged FPS. Lower-VRAM cards benefit most.
- **Smoother, higher-FPS rendering on the CPU side:** a lock-contention fix and a lock-free fast path took one development scene from 87.9 to about 116 FPS at 1080p (same configuration before and after, RTX 3080 Ti; see the table for what that does and does not mean).
- **Fixes for three visible problems:** the intro hatch that stayed closed, flickering smoke (vents, burning cars) and the unlit "Black City" night world.
- **Benchmark PC:** one button beside Options opens a menu to run a repeatable in-game benchmark with your own settings, see its results and keep them in a history. It never touches your saves.
- **New default button artwork:** crisp matte Xbox buttons in their original colours, neutral white keyboard keycaps, mouse button / wheel / side-button art and directional prompts, plus Second Son painted graffiti prompts and First Light neon graffiti prompts. No mod, download, marker or setting is needed.
- **Safer updates:** apply, rollback and recovery from a killed update were verified, with saves, settings, key bindings and mods byte-identical afterwards.

## Renderer and engine optimization

All items below are new since the 11-24 beta unless marked "improved".

- **Residency lock (CPU side).** Native-pass worker threads contended on one exclusive buffer-residency mutex (about 35,000 lookups per frame). It is now a reader/writer (SRW) lock, with a lock-free seqlock fast path for the read-only arena lookup (`ISS_RESIDENCY_FAST_PEEK=0` restores the old path). Development A/B at 1080p: 87.9 → 103–108 FPS, then 104.4 → 111.4 FPS with the seqlock. The command processor waits less on the worker pool and the GPU is busier (74 % → 90 %).
- **Parallel upload copies** (`ISS_UPLOAD_COPY_THREADS`, default from CPU count, at most 3): about +2.5 % in the same scene.
- **Compute prefault** (`ISS_NATIVE_COMPUTE_PREFAULT`, on by default): removes an intermittent heavy-scene slow state. Without it 5 of 8 same-view runs fell to about 100 FPS with millions of native-compute buffer misses; with it 0 of 11 did.
- **Native-pass segment unblock** (`ISS_NATIVE_PASSES_SEGMENT_UNBLOCK`): native-pass segments no longer pile up behind one skipped segment, which made committed RAM keep growing.
- **Adaptive fallbacks** (`iss_adaptive.h`): the renderer decides the effective state from the actual GPU path and logs requested versus effective values. Prefault turns off where native graphics segments cannot run.
- **Synchronization and correctness:** a submission-lock race fix (`sceGnmSubmitDone` / submits-allowed handling); guest-sync and wave-memory barriers on by default; a guard against stale render-target bindings after a live resolution change (written from code review; **not confirmed by reproduction**); HDR overlay protections; the XPPS index database lifetime corrected (`tools/xpps/jobs.py`).
- **Shader and pipeline cache behaviour:** the driver pipeline cache and pipeline preload stay on (they are verified in the package defaults check); shader-compile and cache behaviour is otherwise unchanged from the 11-24 beta.
- **Qualified renderer configuration (new as a checked contract):** `gpu_v2/defaults.env` is now the single source of the shipped defaults and is machine-checked at packaging time (required: wave barriers, guest-sync barriers, frames-ahead 1, native-pass merge, submit interval 2000 µs, texture-lookup memo, GPU profiling off, unified memory off, native passes/materials on, segment unblock, prefault and lean heap on; forbidden: machine-specific CPU pinning and disabling the pipeline cache).

## Memory optimization

- **Lean Lighting Memory** (`ISS_TABLE_LEAN`, default on). The night-lighting data is one 2.86 GB read-only table that was made fully resident. Only its first 4 MB (instance records) now has to be resident; the real lighting data (about 39 MB, scattered) comes through the shaders' own small bindings. Nothing is cut: the shaders still see the full range. Measured A/B on the same save at native 3440×1440: VRAM 5,849 → 3,272 MB (**−2.58 GB, −44 %**), RAM in use 10,152 → 8,287 MB (**−1.87 GB, −18 %**), RAM committed 12,491 → 9,914 MB (−2.58 GB, −21 %). GPU time per frame and the worst-1 % frame time were unchanged; night, dusk and 4 GB-night screenshots were identical to the whole-table reference.
- **Benefit for lower-VRAM cards.** Small cards used to be capped to a 64 MB window of that table, which breaks night lighting. A simulated 4 GB card (8 GB held back on a 12 GB card) showed the lean path using slightly less video memory than the cap (3,286 vs 3,341 MB) while keeping the full table, and night lighting on the 4 GB setting matched the full reference. FPS could not be measured on that simulation (the card was oversubscribed), so no FPS claim is made for real 4 GB cards.
- **Lean heap** (`ISS_TABLE_LEAN_HEAP`): about 0.5 GB less VRAM and 0.8–1 GB less committed memory.
- **Committed-RAM growth fixed:** after 5 minutes the 11-26 build had 15.9 GB committed versus 10.1 GB with the segment-unblock fix (stationary and camera-sweep test).
- **Small-RAM PCs (< 20 GB):** idle host staging buffers are kept at 512 MB instead of 2048 MB. On a simulated 16 GB PC: 10.7 → 9.5 GB RAM in use and 13.9 → 11.8 GB committed at 3 minutes, still 60 FPS, p99 18 ms.
- Graphical quality is not reduced by any of these.

## Graphical corrections

- **Intro hatch stayed closed (present in the 11-24 beta).** A "Black City" workaround patched game code so every world section ignored its install-package wait, which also broke the intro hatch animation. The workaround is now narrow: it only releases the section of the time of day the game actually wants, on Windows, with no code patch (`ISS_INSTALL_GATE_FIX`, `probe.c`, `iss_tod_watch.h`). Verified: the hatch opens in the intro.
- **Black City (unlit night world).** On a reported player save, the dismal-sky section waited for an install pack that never arrived and the city stayed black. The narrow gate logs `wanted time of day section only` and the city lights correctly. Verified on a private copy of a save from a player report (RTX 4060 Ti).
- **Flickering smoke** (vents, burning cars, drained smoke), reported in the 11-24 beta: the shipped renderer defaults were reconciled (wave-memory barriers on, guest-sync barriers on, GPU profiling off by default) and smoke stays steady in validation. The exact cause of the 11-24 flicker is not proven; it is tied to the profiling default by evidence, not by a found mechanism.
- **Cinematics on ultrawide:** the film pipeline is now fitted to a centred 16:9 picture (`ISS_FILM_FIT`; renderer video fill stays off by default).
- These corrections restore the intended behaviour rather than change the look: the Lean Lighting Memory comparison screenshots (dusk, night, 4 GB night) were identical to the whole-table reference. The faithful PS4 configuration and the optional PC enhancement presets remain available in the launcher; no new image-quality reduction was introduced.

## Performance and stability

Measured values only, with their conditions. Percentages are shown per change and are **not** added together.

| Metric | Previous public beta | New beta | Improvement | Test configuration |
|---|---|---|---|---|
| VRAM in use (night-lighting table) | 5,849 MB (whole table; the 11-24 default on cards ≥ 7 GB) | 3,272 MB | −2,577 MB (−44.1 %) | Native 3440×1440, same save, standing, native passes on, 60 FPS cap, RTX 3080 Ti |
| RAM in use | 10,152 MB | 8,287 MB | −1,865 MB (−18.4 %) | same as above |
| RAM committed | 12,491 MB | 9,914 MB | −2,577 MB (−20.6 %) | same as above |
| Average FPS, uncapped, lean on vs off | 70.3 | 69.5 | −1.1 % (within run-to-run noise: performance-neutral) | Native 3440×1440, same save, 200 s |
| Worst-1 % frame, lean on vs off | 18 ms | 18 ms | unchanged | same as above |
| Committed RAM after 5 min | 15.9 GB (11-26 build) | 10.1 GB | −5.8 GB (−36.5 %) | stationary and camera sweep, RTX 3080 Ti |
| Heavy-scene slow state | 5 of 8 runs fell to ~100 FPS | 0 of 11 runs | — | same-view repeated runs, prefault off vs on |
| Average FPS, CPU-side lock contention (before → after) ‡ | 87.9 | 103.4–107.9 | +18 % to +23 % | 1080p native, PS4 draw distance, uncapped, day street standing, cached shaders, RTX 3080 Ti, Core i9-12900 |
| Average FPS, lock-free fast path (before → after) ‡ | 104.4 | 111.4 | +6.7 % | same as above |
| Average FPS, whole chain (87.9 → latest development build) ‡ | 87.9 | ≈116 | ≈ +32 % | same as above; one direct before/after measurement |
| GPU busy / p99 frame time (same scene) ‡ | 74 % / 14 ms | 90 % / 14 ms | GPU better used; p99 unchanged | same as above |

‡ These development A/B runs were taken with an **optional private lighting-shader replacement active in both arms**. That replacement is **not shipped** in this beta, so absolute FPS here is lower. Measured for this beta's own public configuration (no replacement), native 1080p standing, uncapped: **106.7 and 107.0 FPS average, 1 % low 67.0 / 69.4, 0.1 % low 56.8 / 55.1** (the replacement added about +8 %, 115.4 FPS, in the same scene). Public-configuration numbers are not a before/after comparison with the previous beta.

Rows without ‡ compare the same build with a feature off versus on; the 'off' state is the previous beta's behaviour for that feature.

What is **not measured** and therefore not claimed: previous-beta versus new-beta numbers in an identical no-replacement configuration, 0.1 % lows and CPU/GPU frame times for every row, startup and shader-compilation times, streaming throughput, 2560×1440, real low-end GPUs (GTX 1050 Ti 1080p/60 and a locked 120 FPS are **not** validated). Gains are measured on an RTX 3080 Ti and are not guaranteed on other hardware. Stability: no crash, GPU fault or out-of-memory in the 63-minute lean-memory soak, and 0 faults in every validation session listed below.

## Launcher improvements

New since the 11-24 beta (the console-style Home, controller navigation, trophy overview, overlay and updates-preserve-data from the 11-24 beta are not repeated):

- **"Preparing your game" screen** with real progress (for example "Indexing the game files… 13 %") before the first start; the first Play on a clean profile took about 2 minutes while the index and button artwork were built.
- **Responsiveness:** launcher metadata and save scans run off the UI thread, are invalidated by file signatures, and a stale scan can no longer apply to another game.
- **Keybinding capture and effective-binding display:** remapped keys are detected against the defaults and the launcher's key rows and the in-game button artwork follow the player's effective bindings.
- **Prompt style selector:** Automatic, PlayStation, Keyboard & mouse, or Xbox.
- **Overlay announcement** can be dismissed permanently; new First Light wordmark and brush artwork.
- **RecompLauncher:** `recomplauncher.json` now declares `--play --game {game}`, a game-folder check, NVIDIA DLSS input, window / V-Sync / Show FPS / stick dead-zone settings and a Logs action.
- **Classic launcher:** remains in the package as a **legacy, unsupported** option (see limitations); the Qt launcher and RecompLauncher are the supported paths.

## New Benchmark PC functionality

The upstream PR #928 benchmark runner (repeatable in-game benchmark on rails, saved results) is combined here with a launcher menu:

- **Open it** with the **Benchmark PC** button beside **Options** on the Home screen. The menu follows the Options drawer's look.
- **Run benchmark / Stop**, **Mode** (Delsin running = city-walk, or camera flying = city-flight), **FPS cap** (uncapped by default, or 60, or 120), **Results**, and a summary line of the chosen settings. V-Sync is off by default and the runner uses the wall clock.
- **Results** open automatically when a run finishes: average FPS, 1 % and 0.1 % lows, p99 frame time, frames over 50 and 100 ms, GPU busy / idle, CPU per frame, peak RAM and VRAM, shader compilations, plus the build and settings the run used. Results are only comparable when the configuration is the same, and **Run again** repeats the selected record's own settings.
- **Save isolation:** the benchmark uses its own disposable save and settings copy, in a work folder outside your user data; it never reads or writes your saves, settings, bindings or mods. This beta fixes two launcher bugs that stopped the benchmark from starting at all (the work folder was inside your data and the settings copy was written before the runner marked the folder).
- **Second Son only:** First Light has no benchmark entry.
- **Why benchmark:** to compare settings and builds on your own PC and to attach comparable numbers to reports.
- **Tested:** the menu opens and navigates with mouse and keyboard, a Run completes end to end and the Results popup appears automatically. **Not tested:** Stop, the 120 FPS option, controller navigation of the menu, small windows. A first run on a cold shader cache is a functional check, not a performance number.

## Keyboard, mouse and controller improvements

- **174 approved artwork assets** (122 full-keyboard, 27 keyboard-and-mouse, 25 matte Xbox), original art by the project owner, are the **standard default** for everyone: matte Xbox buttons keep their original colours, keyboard keycaps are neutral white, mouse buttons, wheel directions and side buttons have their own art, and directional prompts are included.
- **Effective bindings:** the artwork shown always follows the keys the player actually bound (including remaps made in the launcher).
- **Automatic:** no mod, marker, development flag, separate download or manual activation. The replacement resources are generated from your own installed game files on your PC; nothing from the game is distributed. Intentional PlayStation exceptions (for example the D-pad in Xbox contexts) are preserved.
- **Languages:** the same code path serves every language. Offline, the approved artwork is selected and patched in all 23 installed language atlases (US and EU Second Son, First Light) in both Xbox and keyboard mode (46 of 46 combinations). Runtime-checked: Second Son English and Spanish, First Light English, with Xbox and keyboard/mouse (see Compatibility and validation).

## Second Son and First Light improvements

- **Second Son:** painted graffiti prompts (tilt, shake, spray) in the game's own graffiti style; tilt/shake keys default to **T / G / Y** and the in-tutorial cues follow the effective keys while keeping translations. The native renderer reports the active graffiti keys, and the environment variables `TLG_GRAFFITI_TILT_RIGHT`, `TLG_GRAFFITI_TILT_LEFT` and `TLG_GRAFFITI_SHAKE` can override them (accepted in testing). There is **no in-launcher remapping for the graffiti keys yet**.
- **First Light:** neon graffiti prompts, kept distinct from Second Son's painted art, and the First Light wordmark/brush launcher artwork.
- **Touchpad / swipe replacements and the Xbox swipe renderer** exist in the prompt generator; in-game results for those are not individually verified.
- Each game keeps its own visual identity; Second Son artwork never overrides First Light's.

## Mods and gameplay functionality

- **Restored built-in mods (Second Son 1.07):** **God mode** (Delsin takes no damage; original cheat by Weysincha, ported by sunnyGeezy), **Unlimited energy** (powers, including charged shots, no longer use energy; absorbing still refills), and **Endless video dash** (the dash keeps going while the button is held). Seeding only creates missing files and never overwrites an existing mod selection. Default selections ship as Disable motion blur, Skip intro movie and the camera-speed improvement.
- Verified on an isolated profile: God mode and Unlimited energy listed and worked. Endless video dash was listed but **not functionally tested**.
- A "PUT YOUR DLC HERE" folder is created per game; the launcher only reads which add-ons you own.

## Save protection, updater and installation

- **Update installation** writes only package-listed files, keeps a write-ahead journal and verified backups, and never touches `user`, `savedata`, `savedata_backups`, `cache`, `mods`, `settings.json`, `tlg.ini` or `mods.json`.
- **Verified (13 of 13 checks, on a copy of a profile):** apply, rollback, re-apply, a real process killed mid-update followed by recovery, a second launcher blocked by the install lock, and a modified managed file refused. Saves, settings, bindings and mods stayed byte-identical.
- **Saves:** destructive operations make a safety backup first and are refused while the game runs; zip imports are validated; the save manager detects both the V2 and classic game processes and fails closed if the process query fails (a Windows process-query bug that permanently blocked updating was found and fixed).
- **Existing profiles:** an existing profile (language, prompt style, saves, custom bindings, mods) was upgraded in place by the new build with settings, `tlg.ini` and `mods.json` byte-unchanged; the game itself rewrites a few autosave files on every boot, exactly as the previous build does.
- **Package integrity:** a pinned release contract and review receipt, the renderer-defaults check and a pre-publication package privacy scan run before this beta is published.

## Compatibility and validation

- **Platforms:** Windows 10/11 64-bit (primary). Linux x86-64 (glibc 2.39+) is built by the same workflow and is **experimental**.
- **Game versions:** Second Son **1.07** (US CUSA00223, EU CUSA00004) and First Light **1.04** (US CUSA00575), from your own files.
- **Hardware used for validation:** RTX 3080 Ti, Core i9-12900, 32 GB RAM, Windows 11; Black City was verified on a save from a player report made on an RTX 4060 Ti; a 4 GB card was only **simulated**.
- **Automated tests:** 59 of 59 test modules (853 tests) passed on the final tree (the `test_bench_v2` png-order test is a known intermittent timing flake that also affects the previous source; `test_mods` needs `bash`); packaging checks, frozen launcher self-test and the 13 updater checks passed.
- **Manual sessions (project owner, general visual passes, not itemised per screen):** Second Son English and Spanish, each with Xbox and with keyboard and mouse; First Light English with Xbox and with keyboard and mouse. In each the approved artwork was selected automatically with no marker and 0 faults. A clean profile and an existing profile were started through RecompLauncher-style `--play` and through normal Qt Play.

## Known limitations

- **Benchmark Stop** is untested. **Benchmark PC menu navigation with a controller** is not verified.
- **Graffiti key remapping through the launcher UI is not implemented** (T / G / Y by default; environment-variable override only; the launcher's guide rows still show T / G / Y when an override is active).
- **Language and region coverage:** only English and Spanish (Second Son) and English (First Light) were checked in game; other languages and regions were checked offline only, and uninstalled regions are unverified. A language with no installed text atlas falls back to the English atlas.
- **Runtime colour qualification of the approved artwork is incomplete:** guest-HUD colour and alpha were not individually verified screen by screen. This beta is an authorized experimental distribution; the stable-release gate (`RUNTIME_COLOR_VALIDATED`) stays closed.
- **Classic launcher** is unsupported in this milestone (it did not start the game in the one test).
- **Approved-artwork cache** files from older generator versions are not yet pruned and can accumulate on disk.
- **Frozen updater GUI** (update dialog and helper end to end) has not been exercised.
- **Linux builds** are experimental. The earlier beta's ultrawide, HDR and upscaler notes still apply.
- No private or game-derived shader replacement is included; the lighting performance it gave in earlier private builds (about +8 % at 1080p) is not part of this beta.

## Testing instructions

1. Extract the full ZIP to a writable folder (keep your old copy and saves until you are happy), open **inFAMOUS Second Son.exe**, choose your game folder, and press **Play**. The first start builds an index and the button artwork (about 2 minutes).
2. Check your button prompts match your input device, including after remapping, in the pause menu, map, tutorials and graffiti.
3. Try **Benchmark PC** (Home, beside Options) and compare Results at the same configuration.
4. Report with the game and version, renderer, preset, resolution and the log from **Support**; mention your language and region.

## Credits and acknowledgments

**sunnyGeezy** — beta integration, launcher, approved button artwork, testing and additions, built on **HayatoG's iss_pc** and its contributors. Development assisted by Codex and Claude Code. **Weysincha** — original God mode and unlimited-energy cheats; **SrCapuchino** — language patch (PR #897); **Liondarkz / issn_pc** — prompt texture identification (GPL-2.0); **Playdbunny** — shader-variant table; **junminlee2004** — original intro-skip mod; **(WOLF)** — trophy idea; the **BlueZ project** (libsbc); **Barlow** font (SIL OFL 1.1). The approved button artwork is released under GPL-2.0-or-later. See the repository and bundled licences for the full list.

Full technical changelog: [docs/CHANGELOG-beta-combined-h1.md](https://github.com/HayatoG/iss_pc/blob/developer/docs/CHANGELOG-beta-combined-h1.md)

## Resumo em português (pt-BR)

**Beta experimental**, em relação à Sunny's Beta 2026.11.24: **cerca de 2,6 GB a menos de VRAM e 1,9 GB a menos de RAM** na iluminação noturna (sem alterar a imagem nem o FPS); menos disputa de travas na CPU (um cenário de desenvolvimento foi de 87,9 para ~116 FPS a 1080p, mesma configuração antes e depois, RTX 3080 Ti, com um shader de iluminação privado **não incluído** nesta beta); correção da escotilha da introdução, da fumaça piscando e da "Black City" escura; menu **Benchmark PC** ao lado de Opções; **174 imagens de botões** (teclado, mouse, Xbox fosco) ativadas por padrão, mais os grafites pintados do Second Son e neon do First Light; mods embutidos restaurados (God mode, energia ilimitada, dash de vídeo infinito); atualização com reversão e proteção de saves.
**Limitações:** Stop do benchmark e navegação por controle do menu não testados; remapear teclas do grafite pela interface não existe; idiomas e regiões além de inglês/espanhol só foram checados offline; launcher Classic sem suporte; Linux experimental; a qualificação final das cores da arte não está completa (a versão estável continua bloqueada até isso).