# AGENTS.md — 1:1 Game Reverse-Engineering Standard (inFAMOUS PC)

This file governs every AI coding agent working in this repository. `CLAUDE.md` points here.

It is `templates/AGENTS.md` from [akitaonrails/rea-research](https://github.com/akitaonrails/rea-research)
(commit `46ac5dc`) adapted to this project. A direct request from the owner overrides the queue below.

Read `docs/STATUS.md`, `docs/QUEUE.md` and `docs/binary-manifest.json` before starting work. If
`~/Projects/rea-research` is present, also consult its `docs/` and `skills/`: `rea-game-recomp` applies
here; `rea-1to1-engine-port` does not (this is not an engine port).

---

## 0. Gate 0 — Architecture Lock: Tier 1 (Type C)

**Same-ISA native loader.** The game's original PS4 x86-64 code runs directly on the host CPU; the PS4
libraries are reimplemented (HLE) and GNM/PSSL is translated to Vulkan with shadPS4's video core.

- Never lift the game's x86-64 to C, and never rewrite game physics, AI, combat or level logic.
- Changes to game behaviour are surgical hooks or patches that check the exact build, bytes and match
  count before writing, and fail loudly otherwise.

---

## 1. Copyright, Safety and Clean-Room Rules

1. **Zero copyrighted bytes in git**: no game executables, modules, firmware, keys, extracted assets or
   raw decompiler output (`analysis/raw/`). The synthetic test images excepted in `.gitignore` stay.
2. **Read the user's dump in place**, from the configured game folder. Identify builds against
   `docs/binary-manifest.json`; refuse unknown builds cleanly and report what was observed.
3. **Outside this repo is read-only**: game folders, saves, emulators and sibling repos need the owner's
   explicit permission to be modified.
4. **Licences**: this code is GPL-2.0-or-later (`port/LICENSE`, `port/UPSTREAM.md`). Bring in only code
   compatible with it, keep third-party notices and record the origin.
5. **Never commit or push directly on `developer`**: work on a topic branch. Commit locally on green
   steps; push, open a PR, tag or release only when the owner asks. Commits are authored by the owner,
   with no AI co-author or session lines.

---

## 2. Where the Agent Works

Effort goes into the infrastructure around the game binary: the loader and linker, Orbis HLE, filesystem
and saves, input and audio, GPU command and shader translation, asset-format readers with byte round-trip
tests, and automated oracles.

### The Eight Anti-Drift Prohibitions (zero exceptions)

1. **No prose-intermediary coding**: never summarize disassembly into notes and implement from the notes.
2. **No hand-editing generated code**: change the generator, with exact-match assertions.
3. **No provenance theater**: no address citation above an invented constant or heuristic. A citation
   gives the inclusive byte range, the build it belongs to and how it was verified.
4. **No routine tail truncation**: a reimplemented or hooked routine covers every branch, or says
   explicitly which ranges it does not.
5. **No blind trust in decompiler pseudocode**: check signedness, flags, shifts and fixed-point math
   against the raw instructions.
6. **No host delta, wall clock or host RNG injected into the game's simulation.** Frame-rate and camera
   enhancements sit behind a switch; with the switch off the game behaves as the original.
7. **No screenshot whack-a-mole**: no per-scene or per-shader magic fix where one frame looked wrong.
   Find the general mechanism. A workaround that has to ship is behind a switch and listed in
   `docs/PARKING.md` with what it papers over.
8. **No tautological tests**: expected values come from an independent source (the real binary, a real
   CPU, a PS4 capture, a hardware specification), never from the code under test.

`templates/check_no_drift.py` is **not** part of this repo's checks: it scans only `.gd` and `.rs` files,
so here it would pass without inspecting anything.

---

## 3. Using REA

REA is the microscope and evidence ledger, never a bulk code converter.

- Start with target-free triage (`inspect_binary_layout`, `inspect_native_exports`,
  `inspect_byte_entropy`, `inspect_artifact`), then `open_binary` on the pinned build.
- Work summary-first (`analyze_function`, `xrefs`, `read_bytes`, `trace_native_values`,
  `match_native_functions`, `compare_functions`). Never bulk-decompile into context.
- Record unresolved calls, registers and formats with `record_unknown` and in `docs/STATUS.md`. No silent
  no-op stubs: an unimplemented path is logged and counted.
- On `provider_unavailable` / `unsupported_version`, run `rea doctor` and tell the owner.

---

## 4. Execution Discipline

1. **`docs/QUEUE.md`** is the source of "what next" when the owner gave no direct task. The owner orders
   it; work the top unchecked item, never reorder, append only at the end. **While it is marked as a
   proposal, ask before working it.**
2. **`docs/PARKING.md`**: every side lead or puzzle becomes one line. Do not work it unless it blocks the
   current item's gate.
3. **Relevance test** before disassembly or a REA query: which queue item or owner task does it unblock?
4. **Timebox**: 3 commits or ~3 hours without a commit, with the gate unmoved → record the unknown, add a
   test naming the gap, mark the item blocked, take the next one.
5. **A commit is a checkpoint, not a stop.** Under an approved queue, owner-only questions go to
   `docs/QUESTIONS.md` and work continues with the next item.
6. **Context budget**: `docs/STATUS.md` ≤ 120 lines; long investigations go in `docs/records/NNN-*.md`.
7. **One writer**: subagents research or patch in isolated worktrees; one integrator applies, builds and
   tests before committing. Never weaken a failing gate or re-pin a hash to hide an unexplained mismatch.

---

## 5. Milestones and Gates (Tier 1)

Do not claim a milestone while its automated gate is missing or red. `docs/STATUS.md` says which exist.

- **M0** — builds pinned by hash, and an independent oracle for what is being changed.
- **M1** — loader, linker and ISA rewrite verified (rewritten instructions against a real CPU).
- **M2** — headless, repeatable execution: scripted input and comparable state.
- **M3** — audio and 1× pixel comparison against a reference (PS4 capture or reference rasterizer).
- **M4** — controls, saves, lifecycle and opt-in enhancements, each with an A/B switch.

---

## 6. Before Committing

1. The changed targets build with no new warnings (`port/build.sh`, MSYS2 CLANG64 on Windows).
2. Tests for the touched area pass, run fresh (`port/tests`, as in `.github/workflows/build.yml`).
3. `docs/STATUS.md` records measured results, never prose estimates. Say what was not run.
