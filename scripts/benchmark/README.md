# In-game benchmark / Benchmark no jogo

A repeatable benchmark: the same save, the same route, measured frame by frame, so every change
can be compared with the last one.

## How it works

1. A fresh copy of the save is unpacked into `<work>/user/savedata` for every run, so the game's
   autosaves never move the starting point. The shader cache (`<work>/user/cache`) is kept
   between runs (warm), unless `--cold`.
2. The game starts with default graphics options (its own `bench.ini`, or `--config`). Until
   gameplay, Cross is tapped every 2 s (logos, title, Continue).
3. When gameplay is detected the scripted route starts (`TLG_PAD_REPLAY_AUTO`). **The route runs
   on game frames, not the wall clock** (`TLG_PAD_FRAMES=1`, `route_clock_us` in
   `port/src/runtime_pad.c`): the engine advances a fixed 1/60 s per frame, so the same inputs on
   the same frames move Delsin along the same path at 20 or at 60 FPS. A slow build plays the
   route in slow motion; it does not take another path.
4. Every frame time between the route's first and last flip comes from `frames.csv`
   (`TLG_PERF_FRAMES=1`).
5. Every 10 s of the route (`--checkpoint-ms`) the runtime dumps a frame. The pictures are compared
   with the route's reference pictures (`<work>/reference/<route>/`); a run that strayed (stuck on
   a wall, a different time of day) is marked **DEVIATED** and should not be compared.

## From the launcher

Home has "Run benchmark", the mode ("Delsin running" = `city-walk`, "camera flying" =
`city-flight`) and "Results". A run is `benchmark.py suite --only <scenario> --runs 1` in
`<user>/benchmark`. When it ends, the launcher saves the result with the hardware it ran on (CPU,
GPU with VRAM and driver, RAM, system) in `<user>/benchmark/results.json` (the newest 30,
`port/launcher/bench_results.py`) and opens the results screen (`BenchmarkResults.qml`): the
average against the game's 60 FPS, 1% / 0.1% low, p99 frame time, frames over 50 ms, the hardware,
and every earlier result. Every game log the launcher starts then begins with:

    Hardware: CPU AMD Ryzen 7 5700X3D 8-Core Processor | GPU NVIDIA GeForce RTX 2060 (6 GiB VRAM), driver NVIDIA 621.01 | RAM 31.9 GiB | Windows 11 (10.0.26300)
    Benchmark: 29.4 FPS average, 1% low 17.2, 0.1% low 15.4 FPS, p99 54.2 ms, 76 frames over 50 ms; camera flying (city-flight), 2026-11-30 19:35, build 0bb9b32

(`Benchmark: not run yet` before the first run; a `Benchmark hardware:` line when the result came
from other hardware.) The problem report's log summary shows these lines first.

## Camera on rails (GTA V style), the repeatable mode

`--camera cameras/city_flythrough.cam` flies the main camera along a path instead of replaying
input: `port/src/iss_bench_camera.h` hooks the game's Camera::SetWorldMatrix (eboot 0x581a80) and,
while the benchmark plays, gives the main camera the path's transform for the current game time.
Input routes stray (the game camera's acceleration, physics, a few frames of start offset); camera
paths repeat: three runs of city_flythrough gave 39.4 / 38.8 / 39.3 FPS and checkpoint pictures
within 0.3-2.1 of each other (input routes: 20-50). Geometry and the big city LODs follow the
camera, but the game streams the map itself around Delsin: the city is a grid of sectors
(`art/cache/aN/bN/cN/dN.xpps`), those within reach of the streaming centre are loaded and the 4
nearest also get their `.hires.xpps` (high-resolution textures, awnings, signs, poles); pedestrians
and traffic also spawn there. A camera far from him therefore shows blurry textures and empty
streets. `--env ISS_BENCH_STREAM=1` moves that centre to the rails camera: the sector streamer
(eboot 0x0fd890) asks FUN_00503c10(&image+0x7f111e0) for the position, a walk over focus providers
(Delsin is one), and the hook answers with the camera's position while the path drives the view.
With it the camera-only LOD test matches the picture with Delsin there (same sectors opened, in the
same order). `city-flight` uses it: `cameras/city_flight.cam` flies the city-walk route (1.2 km)
40 m above the street, fully detailed and populated: 29.4 +/- 0.2 FPS over 3 runs on this PC
(RTX 2060 6 GB, Ryzen 7 5700X3D).

The game window must be in the foreground. A window started from a background process (the
second and later runs of a batch) does not get it under Windows' focus rule: city-flight measured
25 FPS instead of 29 in those runs (2026-11-30). benchmark.py now brings the window to the
foreground each run ("game window in the foreground"; `--no-focus` skips it). The port also opts
out of power throttling at start (`Power throttling: off for this process` in the log;
`ISS_POWER_THROTTLING=1` keeps Windows' default), but that alone is not enough: with `--no-focus`
a run with another window in front still measured 25.5 FPS. Don't use the PC while a batch runs.

Paths are written by `make_camera.py` ("t x y z look_x look_y look_z", seconds of game time,
centimetres, Z up; "scene <name>" names the stretch shown on the panel). World coordinates:
`ISS_BENCH_CAMERA_RECORD=<file>` writes the camera every 0.5 s while you play;
`cameras/overview.cam` and `cameras/map_survey.cam` photograph the city from above.

## GTA V style tour

`cameras/district_tour.cam` (scenario `district-tour`): four street-level scenes of the heavy
save's district, an orbit around Delsin in each; between them the camera flies over the rooftops
while Delsin is warped to the next scene over walkable ground. The warp lines are in the same file
(passed as `--actions` too). Scene points come from the exported navmesh (`navmap.py --points`).

## The full benchmark: scenarios

```text
python scripts/benchmark/benchmark.py suite --game D:/infamous_game/CUSA00223 --saves D:/infamous_data/saves --work D:/infamous_data/bench
```

runs every scenario of `scenarios.json` (a save from `--saves` plus the options of `run`) and prints
one table: average, spread, 1% / 0.1% lows, p99, frames over 50 ms. Add a scenario there to keep it
in every comparison. `--only name ...` runs some of them. The saves are not in the repository (they
are the player's own), except `saves/benchmark.zip`, the benchmark's own save for `city-walk` and
`city-flight` (the launcher's two modes).

Reference values on the development PC (Ryzen 7 5700X3D, RTX 2060 6 GB, Windows 11, warm shader
cache, launcher defaults), 2026-11-29/30:

| Scenario | Save | What it does | Average FPS |
|---|---|---|---|
| `market-flythrough` | heavy | camera on rails over the daytime market street: street-level orbit, above the market, over the rooftops | 38.5 +/- 0.1 |
| `market-crowd-3x` | heavy | the same with three times the pedestrians (CPU stress) | 34.9 +/- 0.1 |
| `market-crowd-6x` | heavy | six times the pedestrians (about 120, near the spawner's 128 slots) | not measured yet |
| `district-tour` | heavy | GTA V style tour: four street-level scenes, the camera flies between them while Delsin is warped | 32.8 +/- 0.1 |
| `city-flythrough` | full100 | Queen Anne: close orbit, from above, over the street and back | 34.4 +/- 0.1 |
| `dup-fight` | early | a red zone's own D.U.P. squad (25 Concrete soldiers + 5) brought around an invulnerable Delsin | 43.8 +/- 0.4 |
| `city-walk` | benchmark | Delsin runs 1.2 km from the market to the northern district with the game's own navigation, chase camera | 30.1 +/- 0.4 (launcher 29.7) |
| `city-flight` | benchmark | the camera alone flies the city-walk route 40 m above the street, the world streaming around it | 29.4 +/- 0.2 (launcher 29.3-30.2) |

The four camera flythroughs above were measured without `ISS_BENCH_STREAM` (the world streams
around Delsin, not the camera): their distant sectors are lighter than in `city-flight`.

`city-walk`: `actions/city_walk.txt` makes Delsin walk with the game's navigation (`walk` lines,
MOVE_TO_POINT) along a route planned over the exported navmesh by `navroute.py` (open, walkable
streets), arriving as the 80 s route (`routes/idle_80s.route`) ends; `ISS_BENCH_CHASE=1` puts the
rails camera behind him (`cameras/city_walk.cam` is the same chase path, from `followcam.py`).

## The same game a player runs

Every run starts the game with what the launcher's Play sets (`infamous_run.build_env` defaults):
precise GPU readbacks (`ISS_READBACKS=2`), the locked GPU switches and `BB_HDR=1` (`--no-hdr` to
turn it off). `run.py` alone uses relaxed readbacks, and the game's exposure meter (a GPU readback)
then washes bright scenes out. The options file is recreated for every run (the launcher's
defaults, or a copy of `--config`), so a change made in the Insert menu during a run does not leak
into the next.

## Determinism and stress

- `--seed N` (1234 by default; 0: off): at gameplay the game's random generators start from N.
  The game's own code has no generator; its randomness goes through its libc.prx `rand()`, and
  Wwise audio has its own (`port/src/iss_bench_seed.h`).
- `--density M`: M times the pedestrians (and parked cars): the spawner's ratio, its 80-character
  cap (now 192), its half spawn budget and per-area cap (`port/src/iss_bench_density.h`). The panel
  shows the live pedestrians and cars. In the heavy save 3x = 59 live pedestrians of 60 wanted.
- `--traffic M`: moving traffic times M. The traffic manager sizes its vehicle array once at
  activation; a stub there reserves room for M times the traffic (growing it mid-frame crashed the
  traffic job at 0x5501f2), and the scaling stays within it. Heavy save, 2x: 21 cars instead of 10.

The pedestrian pool has 128 slots: in the heavy save (20 pedestrians at its density level) the
useful maximum is about 6.4x; a larger value is capped there.

## Delsin's actions

`--actions file` (`port/src/iss_bench_actions.h`), lines at route times (seconds, cm, Z up):

| Line | |
|---|---|
| `teleport t x y z yaw [hold]` | the game's teleport; `hold` keeps him there while the area loads |
| `warp t x y z yaw` | a long teleport in 10 m hops, each put on walkable ground open to the sky: the navmesh point on rings of 3 m around the hop whose floor is the first surface a ray cast down from 50 m hits (interiors are on the navmesh too). One long jump drops him through collision that has not streamed in; the washed-out frame after a teleport was the game's death/respawn |
| `navmap t` | writes the loaded navmesh (walkable polygons, world cm) to `ISS_BENCH_NAVMAP`; `navmap.py` draws it as a map (streets low, rooftops high) and lists walkable points |
| `zone t [1]`, `warpzone t`, `redzone t`, `spawnsites t`, `hostile t`, `warphostile t` | real D.U.P. squads from the game's red zones: pick the nearest zone by the centre of its map tiles (`1`: disabled/completed ones too), warp Delsin there, activate it (state 2), spawn its inner proxy sites (the soldiers, with their faction set by the game's scripts), make every non-pedestrian character hostile to Delsin, warp him 12 m from the nearest. In an earlier save (Seattle Center, 32% D.U.P.) this brings 25 D.U.P. Concrete soldiers, 30 hostile. Needs a free-roam save in a D.U.P. controlled district: that save was mid-mission and leaving its area failed the mission |
| `pullhostile t [radius]` | the hostiles are teleported onto walkable open ground on a ring around Delsin (default 15 m), facing him: they attack him. `actions/dup_fight.txt` chains zone → pullhostile (scenario `dup-fight`, save `early`): FPS drops from ~51 to ~39 during the fight |
| `props t` | lists script properties about health (the property table at image+0xd10e40); that is how Delsin's CURRENT_HIT_POINTS (+0xc04) / MAX_HIT_POINTS (+0xc00) were found |
| `incursion t [n]` | the game's incursion spawner; refuses in liberated saves (no task package available) |
| `census t`, `squad t` | characters by faction / the zone instance's soldiers and object classes |
| `snap t` | onto the ground below |
| `walk t x y z [yaw]` | walk/run there with the game's navigation and animation (MOVE_TO_POINT). Heavy save: 20 m along the market street in under 5 s, stopping 0.4 m from the target, and back |
| `spawn t count radius` | copies of a live D.U.P. character's prefab around Delsin (the game's proxy-site spawn), hostile to him. Work in progress: they are created (with the armored vehicle) but stay idle: their behaviour comes from the game's mission system |
| `census t`, `where t` | log the characters by faction / Delsin's position (his +0x120 field and the game's world position, 0x5acc80) |

## On screen

The benchmark turns on the performance overlay with every item (FPS, frame time, GPU, CPU, RAM,
VRAM: `TLG_SHOW_FPS=1 TLG_OVERLAY_ITEMS=127`) and a benchmark panel at the bottom (`TLG_BENCH=1`):
title and scene, progress, live FPS / average / 1% low / 0.1% low, worst frame, draws per frame and
a frame time graph.

## Finding things in memory (diagnostics)

`ISS_CAMERA_SCAN=1|player|position` (`port/src/iss_camera_scan.h`) lists transforms or vectors in
the game's memory that behave like the camera or the player during a scripted route, then puts
hardware write watchpoints on them and logs the code writing them. That is how SetWorldMatrix and
the renderer's view (image+0x7f36890) were found.

## Running it

```text
python scripts/benchmark/benchmark.py run --game D:/infamous_game/CUSA00223 --save save-100%.zip --work D:/infamous_data/bench
python scripts/benchmark/benchmark.py history --work D:/infamous_data/bench
```

`TLG_GAME_DIR`, `ISS_BENCH_SAVE` and `ISS_BENCH_DIR` can replace `--game`, `--save` and `--work`.
The port must be built first (`port/out/tlg-probe.exe`). Pillow (`pip install pillow`) enables
the checkpoint pictures.

| Option | |
|---|---|
| `--runs N` | runs per invocation (default 3; `suite`: 2); the history shows their mean |
| `--label X` | name of this build or setting in the history |
| `--warmup` | one unmeasured run first, to fill a cold shader cache |
| `--cold` | clear the shader cache first (measures first-time stutter) |
| `--config file.ini` | graphics options (a `tlg.ini` saved by the launcher) |
| `--env KEY=VALUE` | extra environment for A/B tests, e.g. `--env TLG_SUBMIT_DRAWS=512` |
| `--route file` | another route (default `routes/city_run.route`) |
| `--camera file.cam` | camera on rails instead of the input route's camera (see above) |
| `--actions file` | Delsin's actions at route times (see below) |
| `--seed N` | the game's random generators start from N at gameplay (default 1234; 0: off) |
| `--density M`, `--traffic M` | M times the pedestrians / the moving traffic (stress) |
| `--checkpoint-ms MS` | a picture every MS ms of the route for the route check (default 10000; 0: none) |
| `--set-reference` | the first run's pictures become the route's reference |
| `--god` | Delsin keeps full health (`ISS_BENCH_GOD=1`: CURRENT_HIT_POINTS refilled every frame), so a fight scenario is not cut short by his death and the checkpoint reload |
| `--no-focus` | don't bring the game window to the foreground (it is by default: a background window runs slower) |
| `--settle S` | seconds to wait between runs, after the previous game has exited (default 0) |
| `--no-hdr` | `BB_HDR=0` (the launcher's "allow HDR" is on by default) |
| `--timeout S` | seconds per run until the route ends (default 420) |

Output, per run: average FPS, median, **1% low** and **0.1% low** (average FPS of the slowest 1% and
0.1% of frames), p99 and worst frame time, frames over 50 and 100 ms, shader compiles during the
route, FPS per 10 s stretch of the route (the same stretch in every run), and the route check.
Logs, `frames.csv` and pictures stay in `<work>/results/`; `history.csv` has one line per run.

## Routes

`routes/*.route` are generated by `make_route.py` (edit a segment there and run it). Format, one
line per state change: `ms buttons lx ly rx ry l2 r2` (ms of game time; buttons as in
`runtime_pad.c`; sticks 0-255, 128 centre).

To record a route by playing it: `TLG_PAD_FRAMES=1 TLG_PAD_RECORD=my.route
TLG_PAD_RECORD_SECONDS=90` records 90 s of game time from the moment gameplay starts, the same
moment the benchmark starts the replay. Then `--route my.route --set-reference`.

## Limits

- Inputs are deterministic; the world is not fully: traffic and pedestrians can differ a little.
  The route check catches the cases that matter.
- The game window must stay in the foreground (benchmark.py brings it there at start): typing in
  another window during the route dropped city-flight from 29-30 to about 25.7 FPS. Don't use the PC
  while it runs, and close other heavy programs.
- A cold shader cache (the first run after an update or `--cold`) lowers the 1% / 0.1% lows a lot
  (2000+ compiles during the route); compare warm runs.
- Windows: `--timeout` of the port is not ported, the script closes the game itself.

## Frame-rate configurations and the route clock (2026-12-01)

`benchmark.py run --fps uncapped|60|120 --vsync off|on --clock wall|frames` (`--fps 30` is a diagnostic).

* **uncapped** (default): no limiter. **60** / **120**: optional limits (BB_FPS_LIMIT). V-Sync is off by default in all of them (the game's present mode is Mailbox;
  Fifo/FifoRelaxed for the optional `--vsync on` test). The engine always runs at its own 60: no engine-rate patch exists or is needed.
* **Route clock: wall** (default, `TLG_PAD_FRAMES=0`, the process clock the game reads). Measured: the world runs in real time at 30, 60 and about 91 FPS (Delsin
  8.9 m per real second at each), so camera rails, actions and checkpoints follow real time. The old `frames` clock (guest frames x 1/60, the PR's) runs ahead of the
  world above 60 FPS and behind it below; it is kept only to compare old results. Limitation: the engine's own frame-time cap is not measured, so at extremely low FPS
  (below about 20-30) the world may slow down while the route keeps real time.
* Qualification (city_flight, 3440x1440 native 100 %, V-Sync off, RC9 exe): route 81.5 s real, camera 13.46 m per real second, 2229-2231 MB read in 77 file opens and
  12213-12252 images created in all three; image uploads within 4 %; buffer uploads about 4.9 MB per frame (so the totals scale with the frame count).
* Every result records the effective limiter, present mode, clock, display refresh, output resolution, hardware, build, save identity and cache state, plus game frames
  versus presented frames, route length over real time, camera speed per real second, streaming bytes/uploads/image creates, GPU utilisation and peak RAM/VRAM.
  History compares only results with the same configuration id. Details: see the benchmark qualification notes in the pull request that introduced the wall-clock runner.
