# Engineering Plan — Post-v5.3 Hardening & QoL

Status legend: `[ ]` open · `[~]` in progress · `[x]` done (verified)

Each task is executed and verified before moving to the next:
clean `-Wall -Wextra` rebuild (and `make lift` when `recomp/lift.py` changes),
inspection of regenerated `recomp/gen/`, targeted unit/stress tests, and a live
smoke run of `./mha2_linux` (boot → main menu → load save → room transitions).

---

## Phase A — Correctness & Robustness

### A1. Unify the meta-spinlock (`0x0051b3b8` / owner `0x00527824`)
- [x] Inventory every inlined acquire/release sequence of the non-atomic
      meta-spinlock (`0x00444470`, `0x004446b0`, `0x004447a0`, `0x00444880`,
      `0x004449c0`, `0x00444b10`, unlock `0x00444660`, EH funclet `0x004f53f0`).
- [x] `recomp/lift.py` `ATOMIC_COUNTER_GLOBALS` peephole: every
      `mov r,[X]; inc/dec r; mov [X],r` → one atomic RMW (52 sites); every other
      store to X (forced lock-steal) → `guest_spin_acquire()` (9 sites); unknown
      access patterns abort the lift. (Chosen over per-site splicing: ~40 sites
      with varying registers.)
- [x] `runtime/guest_sync.c`: `guest_spin_acquire()` + re-entrant
      `guest_owner_lock_enter/leave()`; native `Lock`/`TryLock` patches rewritten on
      the same protocol (TryLock again holds the meta-lock around its
      check-and-set, like the original).
- [x] Verified: 0 raw `0x51b3b8u` accesses left, gen diff limited to the 226
      lock lines; `make test` (`tests/test_guest_sync.c`) 0 violations / 0 lost
      updates over 3×32k mixed acquisitions (legacy 2005 protocol: ~3k
      violations); gdb hit counts show all 6 inlined-lock functions executing
      during boot/menu with no hang.

### A2. Guest memory guard + crash diagnostics
- [x] `runtime/guest_mem.c` (split from `cpu.c`): full 4 GiB + 64 KiB guest window
      reserved `PROT_NONE`, only `GUEST_MEM_SIZE` committed `RW`.
- [x] `runtime/crash_handler.c`: `SIGSEGV`/`SIGBUS`/`SIGFPE`/`SIGILL`/`SIGABRT` on a
      per-thread alt stack; guest fault VA + region, guest register dump, symbolized
      backtrace (`-rdynamic` → `sub_<VA>` frames = guest call stack), copy in
      `mha2_crash.log`, re-raise for core dumps; externally sent signals labelled.
- [x] `--strict-mem` protects guest `0x0–0xFFFF`.
- [x] Verified: `tests/test_guest_mem.c` (heap integrity/coalescing + 7 fault
      scenarios incl. 4 GiB straddle, NULL page, host stack overflow); boot/menu
      clean with and without `--strict-mem`; live `kill -SEGV` shows guest stack
      `sub_004a7227 → … → sub_0048c6b0`. Gameplay `--strict-mem` coverage → B1.

### A3. C++ exception & arithmetic fault diagnostics
- [x] `RaiseException` decodes MSVC `0xE06D7363` (type + catchable chain via
      ThrowInfo, guest `what()`, throw site) before `abort()`. Only throwers in
      `mha2.exe`: STL `_Xlen`/`_Xran` (`length_error`/`out_of_range`/`logic_error`).
- [x] Lifter discovery fix: data-pointer scan rejected functions placed right after
      `ret imm16` (`C2 xx 00`); recovered `exception::what()` (`0x004a6749`) and an
      SEH filter (`0x004a7d56`) — 8134 → 8136 functions, none lost.
- [x] `div`/`idiv` 8/16/32: zero divisor and quotient overflow → `guest_divide_error()`
      (#DE report + abort) instead of host trap / silent truncation; `INT_MIN / -1`
      no longer traps in host code.
- [x] Verified: gdb-injected guest `std::_Xran()` → full report incl.
      `what(): "invalid string position"`; 563k randomized div/idiv results vs
      `__int128` reference + 41 #DE cases; boot/menu clean.

### A4. Small semantic fixes
- [x] FIST/FISTP m16/m32 stored wrapped values for out-of-range input; now x87
      "integer indefinite" via `fpu_to_int()` (7 sites); `__ftol` patch shares
      `x87_ld_to_int()`. Verified bit-exact vs host x87 `FISTP` (800k cases, all RC modes).
- [x] `pushfd` pushes IF (`0x202` baseline) — no live sites in `mha2.exe`.
- [x] Guest threads get an explicit 32 MiB host stack; main thread soft
      `RLIMIT_STACK` raised to 32 MiB.

## Phase B — Testing Infrastructure

### B1. Deterministic input record/replay regression harness
_Pulled forward: KWin/XWayland drops synthetic xdotool button presses, so in-game
smoke tests (load save, walk rooms) need runtime-level input injection._
- [x] `runtime/input_replay.c`: `--record` / `--replay` / `--replay-out`; times relative
      to sync points (`wait video|menu|room`), guest-coordinate mouse injection via
      shared `win32_input_mouse_move/button()`, keys/text through SDL, real input
      suppressed while replaying; `click`/`clickspot` hover first (game ignores
      un-hovered clicks); `shot`/`shotfull`/`hash`/`hotspots`/`expect ...`/`quit`.
- [x] `tools/regress.sh` (+ `make regress`): per-script sandbox (`--game-dir` symlinks +
      empty `mha2.sav/`, sandbox cwd), headless SDL `offscreen` GL, log checks, local
      RMSE screenshot baseline (`work/`, never committed), `--strict-mem` variants.
- [x] `tests/replay/boot_menu.rec`, `tests/replay/smoke_newgame.rec`; docs in
      `docs/REPLAY.md`.
- [x] Verified: 3× full suite incl. `--strict-mem` 12/12 PASS; static-screen guest
      hashes identical across runs/windowed/headless; record→replay round trip;
      user savegames byte-identical after all runs.

### Bugs found by the harness (fixed)
- [x] **Original-game crash race** `0x0042a820` (weighted ambient-variant pick): with no
      item loaded yet the selection stays -1 → `arr[-1]->vfn()` + weight decrement in
      the heap header. Fix via new `GUEST_BUGFIX_INSERTS` lifter hook at `0x0042a8e4`
      (take the function's empty-pool exit). Verified by gdb-forcing the condition
      under `--strict-mem`.
- [x] **Space/H hotspot highlighter dead in most rooms**: (1) exact vtable match
      rejected 11 Location + 5 Minigame subclasses → inheritance probe
      (`hs_vtable_derives()`); (2) `(scene+0x6c)->+0x80` "dialog" guard reads 2 in
      ordinary idle rooms → removed, renderer suppresses markers on detected dialog
      choices (`g_bot_bar_dialog_mode`). Verified `l/001` 24, `l/005` 12, `l/009` 13,
      `l/016` 6, `l/017` 11 hotspots with markers drawn.

## Phase C — Performance & Code Hygiene

### C1. Lifter flag-liveness elimination
- [x] Per-function backward flag liveness in `recomp/lift.py` (`flag_effects()` kill sets
      mirror exactly what each `alu_*` helper writes; CL/zero-count shifts and rep
      cmps/scas are may-defs; call/ret/tail/indirect/HOOKABLE/bugfix-insert edges are
      all-live). Dead results use `nf_*` helpers; dead `cmp`/`test` are dropped.
      `MHA2_LIFT_NOFLAGELIM=1` disables it.
- [x] 27,698 of 68,740 flag computations eliminated (−40%); `.text` 8.24 → 7.75 MB (−6%).
- [x] Verified: `nf_*` vs `alu_*` 5.2M randomized results identical; poison-check lift
      (`MHA2_LIFT_FLAGCHECK=1`: dead flags := 2, 28,514 read sites checked) passes the full
      replay suite incl. `--strict-mem`; negative control (liveness deliberately broken
      for `jne`) aborts within 2 s. Whole-game CPU unchanged within noise (GPU window
      16.8 s → 16.2 s user over the smoke replay) — the game is not guest-CPU bound.

### C2. Split `runtime/gl_renderer.c`
- [x] 5,205 → 3,242 lines: `gl_shaders.c` (GLSL sources, 1,008), `gl_menu.c` (F1 menu,
      853), `gl_dialog_log.c` (Ctrl+L log, 143); private `gl_internal.h` for the 11 shared
      helpers/2 globals. Blocks cut by marker, not hand-edited.
- [x] Verified: zero warnings; new `tests/replay/overlays.rec` (F1 tabs, dialog log, F2
      split, hotspots) baselined *before* the split — post-split RMSE identical to
      run-to-run noise (menus 0.00088 vs 0.00087, dialog log 0.00146 vs 0.00145); full
      suite 3/3.

## Phase D — Features the Original Lacks

### D1. Quick save / quick load
- [x] **Ctrl+S / Ctrl+O** run built-in macros on the replay engine that drive the game's own
      *Kapitelauswahl* screen (Escape → slot 9 → Speichern + name "Quicksave" / Laden) — original
      save code, original thumbnails, no state hacks. Macros nest inside `--replay` scripts
      (script paused), restore the cursor afterwards, and recover (toast + Escape) on failure.
- [x] Guards: only while exploring a room (not menus, videos, cutscenes, dialogs, F1/log);
      quick load requires an existing quick save; slot 9 is only overwritten if it is empty
      or hash-identical to the last quick save (`<game dir>/mha2_quicksave.id`), so a manual
      save there is never destroyed.
- [x] Engine fixes found on the way: SDL_TEXTINPUT injection crashed inside sdl2-compat
      (text now injected via `win32_input_text()`); large single mouse jumps are dropped by
      the game (moves now travel in ≤48 px steps); late events shift the segment so a
      click keeps its hover delay; per-shot RMSE thresholds (`#! threshold`).
- [x] Verified: `tests/replay/quicksave.rec` (guards at menu / monologue / no save, save in
      `l/001`, walk to `l/005`, load back to `l/001` with 24 hotspots, overwrite → label
      "Quicksave"), foreign slot-9 save left byte-identical; full suite incl. `--strict-mem`.

### D2. Rebindable keys + Steam Deck controller profile
- [x] `runtime/input_bindings.c`: 18 actions × 2 keyboard chords + 2 controller buttons,
      persisted as `bind_*` / `pad_*` in `mha2_settings.ini`; conflict displacement;
      Escape / Alt+F4 / Alt+Enter and pad A/B/Start reserved; strict Ctrl/Alt matching so
      plain letters typed into savegame names never trigger hotkeys.
- [x] All keyboard/controller hotkeys dispatch through one `perform_action()`; UI hints
      (dialog log title, menu close row, toasts) follow the live bindings.
- [x] F1 → **4. CONTROLS** tab: Enter/click rebinds slot 1, Left/right-click slot 2,
      Backspace unbinds, Esc cancels, reset-to-defaults row; raw keys (incl. F1) go to the
      capture first; controller-synthesized menu keys are never captured.
- [x] Controller: D-pad Up/Down = quick save/load by default; `docs/STEAM_DECK.md`.
- [x] Verified: `tests/test_input_bindings.c` (matching, conflicts, reserved chords, 36
      chord round trips, 72-entry ini round trip); `tests/replay/controls.rec` (rebind
      Ctrl+L → Ctrl+K in the UI, Ctrl+K opens the log, Ctrl+L no longer does, persisted
      `bind_dialog_log=Ctrl+K`); `tests/replay/controller.rec` (new `pad`/`padtap`
      replay commands: X hotspots, Back menu, D-pad quick save/load); full suite 6/6.

### D3. Lighter distribution (runtime split from asset pack)
- [x] `tools/package_portable_linux.sh --split`: 12 MB runtime `.tar.gz` (binary, 12 libs,
      fonts, launcher, docs, **no game files**), 5.1 GB uncompressed HD asset `.tar` rooted at
      the same folder, `SHA256SUMS`; legacy all-in-one bundle unchanged without `--split`.
- [x] Runtime falls back to `$XDG_DATA_HOME/mha2-remastered/{game_files,hd_assets}` when they
      are not next to the working directory (shared data across runtime versions).
- [x] `docs/INSTALL.md` (layouts, updates, checksums, game file extraction).
- [x] Verified: container rebuild with all new code (symbols checked), ABI checks passed,
      checksums OK, clean extraction of both archives + own game files → bundled binary
      passes `boot_menu.rec`; XDG fallback run from an empty cwd passes `boot_menu.rec`.
- [ ] AppImage / Flatpak not built: `appimagetool` is not in nixpkgs (would need an
      unvetted binary download) and Flatpak needs multi-GB SDK runtimes. Documented.

### D4. Accessibility: text size, dialog pacing
- [x] Measured: the original game already **advances dialog lines on click** (opening
      monologue 38.9 s untouched vs ~11 s with clicks) — documented, no patch needed.
- [x] **Overlay Text Size** (F1 → 3. ASSETS & TEXT, 100–200 %, `overlay_text_scale`): dialog
      log (now word-wrapped via tested `runtime/text_wrap.c`; title splits into heading +
      hint when too wide), hotspot labels, toasts/HUD.
- [x] New replay sync `wait interactive`; `tests/replay/overlay_text.rec`; `tests/test_text_wrap.c`.
- [ ] Follow-up: scaling the game's own in-scene subtitles needs enlarged font metrics behind
      `Font::MeasureText` (0x00486ad0) so layout, wrapping and dirty-rect erase all grow
      together; the vector text is deliberately confined to the measured box today.
- [x] **Dialog Lines: wait for click** (F1 → 3. ASSETS & TEXT, `dialog_hold`, default off).
      Reverse engineered: spoken lines are widgets of two classes (vtables `0x00505c9c`
      skippable, `0x00505e4c` not). The GUI update (`0x0042df20`) calls slot 0xbc `OnTimer`
      (`0x004e8040`) once the game time reaches the widget's wake time; in state 5 (`+0x80`)
      a line ends at its deadline (`+0xbc` = start `+0xb8` + duration `+0xdc`, derived from the
      text: the game has no voice samples) or earlier when slot 0x138 sees a mouse button
      (`0x00527994`, set by the main loop `0x004499b0`) or a queued key after 300 ms. The
      wrapper in `runtime/game_patches.c` keeps moving an expired deadline of the skippable
      class ahead, so only the skip path ends it; the unskippable class keeps its timing (it
      would never end). The speaker keeps its scene animation while a line is held.
- [x] Verified: `tests/replay/dialog_hold.rec` (`#! ini dialog_hold=1`, new `expect dialog`):
      the first two monologue lines stay up 12 s / 9.5 s (original 6.3 s / 3.7 s), clicks
      advance them, switching the option off in the F1 menu lets the monologue finish on its own
      (`wait interactive`); the same script with `dialog_hold=0` fails at the first check.
      Noted on the way: the F1 menu swallows key presses but not their releases, and the game's
      skip check also reacts to queued keys, so closing the menu can skip a line (pre-existing).

- [x] **Dialog Box Backing** (F1 → 3. ASSETS & TEXT, `dialog_box_shade`: Original / Darker
      (default) / Dark). The box behind spoken lines is a shade box (vtable `0x00504b3c`, draw
      `0x004866d0` → `0x004804f0` software darken, level `this+0x7c`; 40 ≈ 16 %). The same class
      draws room transitions (levels 25/125/225) and a menu box (150), so the level is raised
      only in its virtual `SetLevel` (`0x00486870`) when called by the speech widget (class
      `0x00505c9c`, level `+0x124`, default 40 from its constructor `0x00460090`): return addresses
      `0x0046025b` (constructor), `0x004605bd` / `0x004605da` (script setter). Darker = 120,
      Dark = 170; applies to the 1× path and the HD canvas alike (the HD canvas replays the
      darken as a black fill with the measured ratio). Verified on the Al-Dhi conversation in `l/022`.

_Translation layer intentionally deferred._

---

## Phase E — Runtime Audit (2026-11-28), sorted by severity

Line-by-line review of `runtime/` core layers (guest memory/heap, guest sync, CPU/ALU/x87
helpers, kernel32, DirectSound, AVI/DirectShow, HD asset loading, game patches); renderer,
DirectDraw heuristics and `recomp/lift.py` reviewed on their hot paths only.

### High — audible / visible to players

#### E1. Audio limiter discontinuity (`runtime/win32_dsound.c`)
- [x] The "soft clipper" passed samples through unchanged up to |x| = 0.85, then switched to
      `tanhf(x)`: `tanh(0.85) ≈ 0.69`, so the output jumped by ~0.16 at the threshold.
      Loud mixes (several buffers + EQ shelves + reverb) crackled instead of limiting.
- [x] Fix: header-only `runtime/audio_limiter.h` `audio_soft_limit()`, continuous soft knee
      `t + (1-t)·tanh((|x|-t)/(1-t))` (slope 1 at the knee, saturates at ±1.0).
- [x] Verified: `tests/test_audio_limiter.c` (`make test`): identity below the knee, odd,
      monotonic, bounded, max output step = input step over [-8, 8] in 2⁻¹⁶ steps; the same
      test fails on the old curve (0.850 → 0.691 drop at the knee);
      `tools/regress.sh --strict-mem` 16/16 passed.

#### E2. HD cutscenes decode single-threaded on Core 0 (`runtime/win32_avi.c`)
- [x] `AVCodecContext.thread_count` defaulted to 1, and FFmpeg worker threads would inherit the
      guest Core-0 pin anyway. Benchmark on `mha2il.mp4` (3200×2400 H.264, 200 frames):
      4.86 s single-threaded (≈41 fps, 1.6× real time on a fast desktop core) vs 0.56 s threaded.
- [x] Fix: `thread_count = 0`; the guest thread unpins around `avcodec_open2()` (decoder threads
      are created there) and re-pins with the new `runtime_repin_current_thread()` (`main.c`).
      Frame 0 is decoded in `ff_open()` so the decoder's start-up latency is paid before the
      game starts its playback clock.
- [x] Only presented frames are converted to RGB (`ff_frame_rgb()`, both the AVIFile/DrawDib and
      the DirectShow path); decoding goes into a scratch frame because `avcodec_receive_frame()`
      unrefs its output even on EOF.
- [x] Each video now logs `[AVI] Closed '<name>': N decoded, M presented, X ms/frame decode,
      max lag K frames` (useful in player bug reports).
- [x] Verified (15 s of the HD intro, headless replay): guest-thread decode+convert
      **29.4 → 2.0 ms/frame**, 375/375 frames presented, no skipped frames; `/proc` shows the 16
      `av:h264:df*` threads on all cores and the 4 guest threads still on CPU 0.
      (The intro uses AVIFile + DrawDibDraw, not DirectShow.)

#### E3. Three divergent CP1252 → UTF-8 converters
- [x] `win32_user_gdi.c` `cp1252_to_utf8()` (GDI `TextOutA`) lacked 0x82 `‚`, 0x85 `…`,
      0x91/0x92 `‘ ’`; `win32_ddraw.c` `font_cp1252_to_utf8()` lacked 0x82; `game_patches.c`
      `hs_cp1252_to_utf8()` differed again. A `’` became a C1 control character in the HD text.
- [x] Fix: header-only `runtime/cp1252.h` (complete Windows-1252 table + UTF-8 encoder) used by
      all three. The same table now drives `MultiByteToWideChar`/`WideCharToMultiByte` (they
      mapped 0x80–0x9F to C1 controls) and `win32_input_text()` (typed `€`/`’`, 3-byte UTF-8,
      were dropped; C1 code points are no longer passed to the game).
- [x] Verified: `tests/test_cp1252.c` (`make test`): all 251 defined bytes identical to glibc
      iconv `CP1252`, the 5 undefined ones rejected there, byte ↔ code point round trip.
- [x] Measured impact (text strings in the 115 extracted `._dat` scripts): the game only uses
      `–` 0x96 (176×) and `’` 0x92 (1×, "gibt’s"); the dialog font path already handled both, so
      the visible effect is limited to `TextOutA` strings and typed input — lower than estimated.

### Medium — stalls, latent correctness

#### E4. Room-change stall on the GL thread (`runtime/hd_assets.c`, `runtime/gl_renderer.c`)
- [x] On a `bg_cache_acquire()` miss the 4K background was decoded synchronously on the GL
      thread (= the game's main thread), the `_wide` sibling decoded + vertically flipped after
      it, and the decoded CPU copy (`g_cached_img`, 30–70 MB) kept after upload. Measured:
      **270–930 ms frozen game per room / menu change** (3200×2400 + 4268×2400 menus worst).
- [x] Root cause of half the decode time: `avformat_find_stream_info()` decoded every image
      once just to probe it (165 of 331 ms for `x/001/img/objBg.webp`). The image demuxers
      (webp/png/jpeg/bmp) know the codec at open, so `decode_image_ffmpeg()` now probes only
      when the codec is unknown — this halves every HD image decode (sprites, pre-decoder,
      index build).
- [x] Fix: two unpinned background-decoder threads (`hd_assets_prefetch_bg()` /
      `hd_assets_take_bg()`) decode main image and `_wide` sibling in parallel (flip done
      there). The loading thread's `Unlock` of a matched room surface starts the job
      10–300 ms before the first `Blt` (`gl_renderer_prefetch_hd_background()`, skipped when
      already in the GPU cache). Buffers are freed right after upload.
- [x] Measured (GL-thread block per miss, before → after): `x/001` menu 935 → ~290 ms,
      `x/006` 745 → ~200 ms, `l/001` 268 → 22 ms, `l/005` 293 → 93 ms.
- [x] Follow-up: the main menu and chapter selection backgrounds (`x/001`, `x/006`, the
      largest ones incl. 4268×2400 wings) are prefetched at startup, during the intro video.
      Measured with a 60 fps cap (`--vsync off --fps 60`): main menu 320 → ~90–120 ms, chapter
      selection 260 → ~160 ms (wait 170/105 ms → 0). `x/006` stays decoded in RAM (~70 MB) until
      the player clicks "Spielen".
- [x] Tried and dropped (measured on NVIDIA RTX 5070 Ti): what remains is the driver's transfer
      of 30–40 MB per texture, not the mipmap generation. A CPU mip chain built by the workers
      uploaded *slower* (defining level 1 waits for level 0's transfer), a PBO upload took ~1 s
      per menu (driver slow path), and BGRA instead of RGBA made no difference. Hiding the rest
      would need a shared upload context plus showing the 1× background until it is done.

#### E5. Critical-section pool exhaustion is silent (`runtime/win32_kernel.c`)
- [x] `get_or_init_cs()` returned NULL once 1023 slots were used (objects freed without
      `DeleteCriticalSection` leak a slot), and Enter/Leave then silently became no-ops.
- [x] Fix: the pool moved to `runtime/guest_sync.c` (`guest_cs_init/enter/leave/delete()`),
      grows in chunks of 1024 up to 65535 slots (lock-free lookup, free-slot hint, log line on
      each doubling) and prints one `ERROR` if even that is exhausted.
- [x] Verified: `tests/test_guest_cs.c` (`make test`): 8 threads × 20000 recursive enters
      without a lost update, 5000 never-deleted sections all lock, deleted slots are reused,
      the hard cap does not crash.

#### E6. `rep movsb/movsd` use `memmove` (`runtime/cpu.h`)
- [x] For overlapping forward copies (`0 < edi - esi < n`) x86 replicates the pattern
      (LZ-style back-references); `memmove` does not. Fix: `rep_movs_fwd()` copies element by
      element when the destination starts inside the source, `memmove` otherwise; `rep movsw`
      got the same fast path.
- [x] Verified: `tests/test_cpu_semantics.c` `[str]`: 20000 random `rep movs/stos` (≈3600
      overlapping) identical to the per-element `str_*` loop; fails with the old `memmove`.

### Low — performance polish & hardening

#### E7. Per-draw `glGetUniformLocation` (`runtime/gl_renderer.c`)
- [x] 89 call sites, 5 string lookups per sprite quad. Fix: `uloc()` caches the location
      per (program, name literal) in a 256-entry table (46 distinct pairs), reset when the
      programs are deleted at shutdown.

#### E8. `rep stosd/stosw` scalar loops (`runtime/cpu.h`)
- [x] 114 lifted call sites (the game's `memset`); writes through `g_mem` forced reloads of
      `c->edi/ecx/df` every iteration. Fix: forward fast path on locals (`memset` for
      byte-uniform `eax`, vectorizable loop otherwise). Covered by `[str]` above.

#### E9. Denormals on the audio thread (`runtime/win32_dsound.c`)
- [x] Reverb comb/allpass and biquad states decay into denormals after loud → silent
      transitions. Fix: FTZ/DAZ (MXCSR) set on the first callback of each audio thread
      (the one-time flag is now thread-local, so a reopened device is unpinned too).

#### E10. Monotonic waits (`runtime/win32_kernel.c`)
- [x] `make_abs_timeout()` used `CLOCK_REALTIME`; NTP/clock changes stretched or cut guest
      `WaitForSingleObject` timeouts. Fix: thread/event/semaphore/mutex condvars are created
      with `CLOCK_MONOTONIC` (`init_wait_cond()`), deadlines use the same clock.

#### E11. `SetFilePointer` sign extension (`runtime/win32_kernel.c`)
- [x] With `lpDistanceToMoveHigh` set, the low dword was sign-extended before OR-ing the high
      dword. Harmless for this game's files, but wrong. Fix: `high << 32 | (uint32_t)low`.

#### E12. `fpu_save`/`fpu_rstor` use doubles (`runtime/cpu.h`)
- [x] Stored ST(i) as 64-bit doubles in a custom layout instead of the 80-bit FSAVE layout;
      the one call site (CRT math-error path: save, call handler, restore) lost 11 mantissa
      bits of every live x87 register. Fix: `mem_wf80`/`mem_rf80` at 28 + i·10.
- [x] Verified: `tests/test_cpu_semantics.c` `[fsave]`: layout and exact 80-bit round trip.

#### E13. `DSBLOCK_FROMWRITECURSOR` (`runtime/win32_dsound.c`)
- [x] `Lock()` used the play cursor instead of the reported write cursor (play + 2048).
      Fix: `ds_play_cursor()`/`ds_write_cursor()` shared with `GetCurrentPosition`.

#### E14. Replay flake: main-menu click ignored (`tests/replay/*.rec`, `runtime/input_replay.c`)
- [x] Found while verifying E2/E3: the first main-menu click (`click 60 553`) was sometimes
      ignored and the wait for `x/006` timed out. On 2026-11-29 it became deterministic (6/16
      failing, also with the unchanged v5.6.2 runtime), which made it debuggable.
- [x] Root cause (harness, not runtime): `inject_move_to()` queued all ≤48 px steps of a move
      at once, so the game read them in one `GetDeviceData` call (24 events in one frame) and,
      depending on its frame timing, dropped the whole motion like one large jump: the cursor
      stayed at 0,0 and the click landed on nothing. The same path as separate moves 60 ms apart
      always worked.
- [x] Fix: moves glide, one ≤48 px step every 16 ms (`glide_step()` in `input_replay_poll()`);
      the script clock holds while gliding, so a click's 250 ms hover starts on arrival, and a
      `button` with coordinates glides there first. The intro skip in `smoke_newgame`,
      `controller` and `quicksave` waits with `wait interactive 60` instead of a fixed 11 s
      (a skip click landing between two dialogue lines is lost; the monologue then ends on its own).

## Phase F — Follow-ups after the audit (2026-11-29)

#### F1. Sprite decode stalls on the game thread (`runtime/hd_assets.c`, `runtime/gl_renderer.c`)
- [x] Measured (`smoke_newgame`): 76 HD sprites decoded synchronously on the GL/game thread on
      first draw, 427 ms in total, up to 17 ms each (= a dropped frame). Causes: one
      pre-decoder thread working through the room set in file order (`l/001` has 107 sprites,
      it had 96 slots), character (`s/`) and UI (`g/`) sprites never pre-decoded, the cursor
      path re-decoding on every hover-frame switch, `glGetIntegerv` per upload.
- [x] Fix: decoder pool, 3 unpinned workers, priorities demand > animation look-ahead > room set >
      UI set. The room set starts at the room surface's `Unlock` (with the background
      prefetch); the next 6 frames of an animation are queued on upload and on cache hits,
      and frames found on the GPU are marked used so they are not the next LRU victims. A
      miss waits for an in-flight decode; HD is always what gets drawn (no 1× fallback).
      Cursor frames: 8-entry LRU (`hd_cursor_image()`).
- [x] Result: 76 → 10 misses (427 → 67 ms) in `smoke_newgame`, no room-sprite misses, no waits.
      Remaining: walk frames after a direction change. The game picks the walk frame from the
      distance walked (e.g. `walkE` f019 f020 f022 f023 f027 f016 f017 …), so there is no
      sequence to predict; decoding all 8 directions ahead (~550 MB) is not worth ~8 ms each.
- [x] Test robustness found on the way: `wait interactive` now needs the room to stay
      interactive for 1 s (it was satisfied in the gap between two monologue lines right after
      a skip click); `overlays` lets the intro monologue finish instead of clicking through it
      (a click that lands after the monologue made the chicken comment on the chair, which
      then showed up in the dialog-log screenshot).

#### F2. Sanitizer builds (`Makefile`)
- [x] `make SANITIZE=address,undefined BUILD_DIR=work/build_asan TARGET=work/mha2_asan`
      instruments the runtime and the unit tests (not the generated code). With sdl2-compat,
      ASan's `dlopen` interceptor hides sdl2-compat's RUNPATH: put its SDL3 directory on
      `LD_LIBRARY_PATH`. `ASAN_OPTIONS=handle_segv=0:allow_user_segv_handler=1:use_sigaltstack=0`
      leaves SIGSEGV and the per-thread signal stack to the crash handler (otherwise ASan
      munmaps the crash handler's heap-allocated stack at thread exit and aborts);
      `LSAN_OPTIONS=suppressions=tools/lsan.supp` ignores the signal stacks of guest threads
      still running at `ExitProcess`.
- [x] Results: unit tests clean; all 8 replay scripts with the ASan+UBSan runtime: no memory
      error, no undefined behaviour, no leak. The slower ASan build exposed two more fixed-time
      steps in `quicksave.rec` (quick load right after entering `l/005`, hotspot check 3 s after
      loading); both now `wait interactive`.

#### F3. CI (`.github/workflows/test.yml`)
- [x] `make test` on every push / pull request (Ubuntu 24.04, DejaVu font for
      `test_text_wrap`). The runtime itself cannot be built there (`recomp/gen/` comes from the
      user's `mha2.exe`); the replay suite stays local. Checked in an `ubuntu:24.04` container:
      all tests pass.

#### F4. Horizontal line in the split outdoor rooms (HD pack, `tools/`)
- [x] Reported: a faint bright line across `l/022` (arrival in Egypt). Located with the replay
      harness on a sandboxed copy of the player's save (16:9, 2560×1440): game y = 324, where
      `objWolken` + `mskBg` (y 224..323, logged from `gl_canvas_blit_hd_sprite` under gdb) meet
      `objBgU` (y 324..524). Gone with HD assets off, so not the renderer.
- [x] Cause: the 1-bit-alpha sprite path of `tools/upscale_transformer.py --apply-sprites` /
      `tools/upscale_alpha_sprites.py --non-tbl2` padded the alpha with zeros and blurred after
      cropping: the last 6 HD rows of every border that is opaque in the original faded to
      ~245..202 (the 1x `mskBg` bottom row is 255), and the sky showed through. 433 of 802
      transparent 1-bit-alpha sprites in 55 rooms (frame pieces `objVL`/`objVR`/`objOL`, props, items).
- [x] Fix: edge-replicated alpha padding, blur before the crop (both tools); `tools/fix_sprite_edges.py`
      repairs existing packs without a GPU (outer 8 HD px raised to the inner value where the 1x
      border is opaque; idempotent; backup). Seam contrast at the line: 14.9 -> 6.9 (rows around: 4-5);
      what remains is the texture change between two separately upscaled layers and a top row of
      the opaque `objBgU` ~2 levels darker (opaque sprites are upscaled unpadded; not visible).

#### F5. No OpenGL after a NixOS system update (`Makefile`, `runtime/gl_renderer.c`)
- [x] Reported: `./play.sh` suddenly opened a small low-res window, `F1` did nothing. The binary
      (linked 2026-12-02, glibc 2.42) predated a NixOS update (Mesa 26.3.1, `libgallium` needs
      `GLIBC_2.43`): on Wayland/Mesa `SDL_CreateWindow(SDL_WINDOW_OPENGL)` failed with "Could not
      get EGL display" and `gl_renderer_init()` silently took the `SDL_Renderer` 800x600 fallback.
      `make` saw no source change, so `tools/update.sh` never relinked; `nix-shell` already had
      glibc 2.44 / sdl2-compat 2.32.74 / FFmpeg 9.0.2. Headless replays (`offscreen` -> NVIDIA EGL)
      still got GL and passed.
- [x] Fix: `$(BUILD_DIR)/build_env.stamp` (compiler path + version + all flags) as a prerequisite
      of every object/test/link -> a changed environment rebuilds everything once. The fallback
      logs `[GL] ERROR` with the SDL error and never saves settings (`F6`/`F11` pressed there had
      persisted HD off / windowed); `tools/regress.sh` fails without the `[GL] OpenGL 3.3 Core` line.
- [x] Verified: the old binary vs a fresh build on the real Wayland session (no GL vs GL); forced
      EGL failure (`__EGL_VENDOR_LIBRARY_FILENAMES=/nonexistent.json`) -> message, replay FAIL,
      settings untouched; runtime builds warning-free against FFmpeg 9 / gcc 16.
