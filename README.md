# shadps4-open-test

Freely redistributable synthetic PS4 guest workloads for developing and regression-testing
[shadPS4](https://github.com/shadps4-emu/shadPS4), built with OpenOrbis + OpenGNM and
without an official Sony SDK, extracted Sony PRX/sysmodules, commercial-game assets, or
commercial-game shaders.

## Stage 0 prototype

The first target is `gpu_solid_rt`: a deliberately small GNM raster/readback test.

It:

1. creates a 64x64 linear `R8G8B8A8_UNORM` render target in CPU+GPU-readable direct memory;
2. clears the guest backing memory to zero;
3. runs a PS4 GFX7 vertex/pixel shader pair built from GLSL authored in this repository;
4. draws one oversized fullscreen triangle whose fragment shader writes exact opaque white;
5. uses an EOP event with color-buffer flush;
6. reads sixteen interior pixels back from guest CPU memory;
7. emits a machine-readable result marker:

```text
SHADTEST name=gpu_solid_rt status=PASS samples=16 expected=ffffffff
```

This is intentionally stronger than the current OpenGNM `hardware_smoke`: that smoke validates
submit/EOP, but its visible status buffer is filled by the CPU and its GNM draw has zero
vertices.

The test uses current OpenGNM APIs directly. `freegnm-examples` was used as a reference for
known-good pipeline structure, but neither freegnm nor its shared compatibility layer is a
stage-0 build/runtime dependency.

## Important oracle caveat

Current shadPS4 defaults disable GPU readbacks and linear-image readback. Therefore guest CPU
verification of a GPU-written render target is not a neutral renderer-only oracle.

By default, `scripts/run-test.py` creates an isolated shadPS4 `XDG_DATA_HOME` whose
`shadPS4/config.json` contains:

```json
{"GPU": {"readbacks_mode": 2, "readback_linear_images_enabled": true}}
```

Current shadPS4 reads `config.json`; a lone legacy `config.toml` triggers a modal migration
dialog. The runner also pre-creates `shadPS4/home/1000/` because shadPS4 otherwise shows a modal
"Save Migration" dialog on every fresh user directory, which hangs an unattended run.

`--elf PATH` boots an executable from another folder instead of `out/<test>/<test>.elf`. That
folder becomes the game folder, for tests that depend on its name or on what sits next to it.

So `gpu_solid_rt` deliberately validates a combined path:

```text
shader/raster/render-target correctness
             +
linear GPU -> guest CPU readback
```

A later VideoOut/screenshot test should give an independent raster/presentation oracle, and a
later dedicated test should isolate coherence/readback behavior.

## Current status

The repository scaffold, pinned dependency bootstrap, first guest test and host runner are
implemented. The design and current upstream findings are recorded in
[docs/research-2026-10-05.md](docs/research-2026-10-05.md).

The planned progression from the current raster/readback baseline toward buffer coherence,
page false-sharing and UMA-focused workloads is documented in
[docs/memory-uma-test-roadmap.md](docs/memory-uma-test-roadmap.md).

`gpu_solid_rt` has been built from a clean checkout and run on shadPS4 `dade3af` with Mesa
lavapipe (CPU Vulkan) under Xvfb. It passes with no critical shadPS4 log lines once shadPS4
carries the two fixes described below; on stock `dade3af` the runner reports an
infrastructure failure, because shadPS4 aborts on the test's end-of-pipe packet. Two
negative controls fail as expected: readbacks disabled gives `got=00000000`, and a red fragment
shader gives `got=ff0000ff`. The fixes that run needed (build, ELF format, config, shader footer,
shadPS4 first-run dialog, OpenGNM EOP packet) and the logs are recorded in
[the baseline report](https://github.com/kaaburgh/opengnm/blob/claude/magical-ride-7m5mrn/review/SHADPS4_LAVAPIPE_BASELINE.md).

Not yet run on hardware GPUs (AMD/NVIDIA) or on a PS4.

## Dependencies

Pinned build inputs are recorded in [deps.lock](deps.lock).

Stage-0 build dependencies:

- OpenOrbis PS4 Toolchain v0.5.4: guest compiler/sysroot/link/runtime inputs;
- OpenGNM: GNM implementation/API, MIT; pinned to the kaaburgh/opengnm fork, which carries fixes not yet upstream;
- opengnm-psbc: SPIR-V -> PS4 GFX7 shader compiler, MIT project with vendored Mesa code; pinned to the kaaburgh/opengnm-psbc fork, which adds the buffer-resource ABI documented in [docs/psbc-resource-abi.md](docs/psbc-resource-abi.md) and uses the real GCN LDS, register and wave-size limits;
- SPIRV-Headers and Vulkan-Headers: host-side psbc build inputs;
- `glslc`: GLSL -> SPIR-V.

`freegnm-examples` is pinned only as a research/reference baseline and is not built by the
bootstrap script.

No extracted Sony runtime module is copied into this repository.

## Fresh Ubuntu build

Install the small test-suite-side host tool set first. For Ubuntu this is approximately:

```bash
sudo apt update
sudo apt install -y git curl ca-certificates make clang lld llvm glslc \
    python3 python3-mako
```

Then:

```bash
git clone https://github.com/kaaburgh/shadps4-open-test.git
cd shadps4-open-test

bash scripts/bootstrap-deps.sh
bash scripts/build-test.sh gpu_solid_rt
```

`bootstrap-deps.sh` downloads the official OpenOrbis v0.5.4 Linux toolchain archive, verifies
its published SHA-256, checks out the source dependencies at exact revisions, applies any
local `patches/opengnm-psbc/*.patch` (there are none at the moment; the pinned fork already
contains the resource ABI), builds `opengnm-psbc`, and builds the OpenGNM Orbis static library
under `.deps/`. The psbc patch set is SHA-256 stamped: an unchanged repeat bootstrap is a no-op
for psbc, while a changed patch set resets the checkout to `OPENGNM_PSBC_SHA`, reapplies the
patches and rebuilds it. A patch that fails to apply stops the bootstrap before the stamp is
written. Every bootstrap ends the psbc step by running the resource-ABI verifier below, so a
stale compiler, or one without the resource ABI, fails there instead of in a guest test.

The local psbc resource ABI supports set-0 UBO/SSBO buffer descriptors with a full 64-bit
descriptor-table pointer. Unsupported descriptor/user-data forms fail compilation instead of
silently lowering to a null descriptor. See
[docs/psbc-resource-abi.md](docs/psbc-resource-abi.md) for the exact table and user-SGPR
contract.

### Verify the psbc resource ABI

After bootstrap, the descriptor ABI can be checked without shadPS4:

```bash
python3 tooling/verify-psbc-resource-abi.py
```

The verifier compiles small GFX7 compute shaders and decodes the relevant Sea Islands SMRD and
MUBUF words directly. For two SSBOs at bindings 0/1, and for a UBO at binding 0 plus an SSBO at
sparse binding 2, it verifies V# loads at DWORD offsets 0/4 and 0/8 from the
`PTR_INDIRECTRESOURCETABLE` SGPR pair. It checks that each loaded V# is consumed: the SSBOs by
MUBUF, the UBO by `s_buffer_load`. Every resource must come from those loads, with no constant
`s_mov` overwriting a loaded V#. It also verifies compile-time
rejection of set 1, descriptor arrays and `gl_NumWorkGroups`. Run against upstream
opengnm-psbc (`OPENGNM_PSBC_BASE_SHA` in `deps.lock`), it fails because no V# is loaded from
the table.

If an executable built from `OPENGNM_PSBC_BASE_SHA` is available, pass it as
`--baseline-psbc /path/to/opengnm-psbc` to additionally require byte-identical output for the
resource-free `gpu_solid_rt` vertex and fragment shaders. CI does this on every pull request.
The baseline also gets the fork commits in `OPENGNM_PSBC_BASE_PICKS`, which change code
generation outside the ABI.

The expected guest output is:

```text
out/gpu_solid_rt/
├── gpu_solid_rt.elf
└── assets/
    ├── fullscreen.vert.sb
    └── solid.frag.sb
```

## Build current shadPS4 on Ubuntu

Current upstream recommends Clang 19. On Ubuntu 24.04, Clang 19 otherwise picks up GCC 13's
libstdc++, which lacks C++23 pieces shadPS4 uses (`std::ranges::to`), and CMake needs
`clang-scan-deps` for C++ module scanning:

```bash
sudo apt install -y clang-19 clang-tools-19 libstdc++-14-dev ninja-build
git clone --recursive https://github.com/kaaburgh/shadPS4.git
cd shadPS4
cmake -S . -B build/ -G Ninja -DCMAKE_C_COMPILER=clang-19 -DCMAKE_CXX_COMPILER=clang++-19 \
    -DCMAKE_CXX_COMPILER_CLANG_SCAN_DEPS=/usr/bin/clang-scan-deps-19
cmake --build build --parallel "$(nproc)"
```

See the upstream Linux build document for the full distro package list.

The kaaburgh/shadPS4 fork's `main` carries the two shadPS4 fixes these tests need on lavapipe.
It also carries fixes for other bugs that several HLE tests target, so on upstream shadPS4
those tests are expected to fail. To test upstream shadPS4 anyway, clone
`shadps4-emu/shadPS4` and apply the single commit on each of the fork's
`upstream-pr/08-eop-int-sel-3` and `upstream-pr/09-sparse-arena-limits` branches. The fork
rebases those branches onto upstream from time to time, hence the forced fetch:

```bash
git fetch https://github.com/kaaburgh/shadPS4.git \
    +upstream-pr/08-eop-int-sel-3:fix/eop-int-sel-3 \
    +upstream-pr/09-sparse-arena-limits:fix/sparse-arena-limits
git cherry-pick -n fix/eop-int-sel-3 fix/sparse-arena-limits
```

Why the fixes: OpenGNM's `sceGnmDrawCmdEventWriteEop` emits `EVENT_WRITE_EOP` with
`INT_SEL=3` (`SEND_DATA_AFTER_WR_CONFIRM`): write the data after write confirmation and send
no interrupt (Mesa RADV documents it as "Wait for write confirmation before writing data, but
don't send an interrupt"). Upstream shadPS4's `EVENT_WRITE_EOP` handler reaches `UNREACHABLE`
for that selector and the emulator aborts right after the label write, so a polling test
could print PASS while shadPS4 crashes (the runner now rejects that). The first fix accepts
selector 3 as a no-interrupt case. It deliberately does not copy shadPS4's `RELEASE_MEM`
handling, which treats 3 like an interrupt request. The guest packet is left as OpenGNM emits
it rather than adapted to the emulator.

The second fix sizes the buffer cache's sparse arenas within the device's limits. Upstream
shadPS4 backs guest buffers with fixed 4 GiB sparse buffers, but a Vulkan buffer may not exceed
`maxBufferSize` and has to fit in `sparseAddressSpaceSize`. Lavapipe reports 4 GiB - 1 and
2 GiB, so the first guest buffer bind fails with `ErrorOutOfDeviceMemory` and the emulator
aborts. Buffer workloads such as `buffer_compute_roundtrip` hit this; `gpu_solid_rt` does
not, because it uses no buffers. With the fix, lavapipe gets 1 GiB arenas (the log prints
`Using 0x40000000-byte sparse buffer arenas`), and devices that allow 4 GiB arenas keep them.

## Run

With a Vulkan-capable X11 or Wayland session:

```bash
cd /path/to/shadps4-open-test

SHADPS4=/path/to/shadPS4/build/shadps4 \
    bash scripts/run-test.sh gpu_solid_rt
```

The host runner:

- uses an isolated shadPS4 config unless `--use-host-config` is passed;
- writes readbacks Precise into that config, or the mode given by
  `--readbacks precise|relaxed|disabled`;
- sets `SHADPS4_UMA_SHARED_BACKING=1` with `--shared-backing` (UMA E3 research builds of
  shadPS4), and removes it from shadPS4's environment otherwise;
- starts the isolated user directory from scratch on every run, merges `out/<test>/config.json`
  and `--set Section.key=value` into its config, and copies `out/<test>/user/` into it (a test's
  Makefile writes these, e.g. generated trophy data);
- fails the run if a shadPS4 log line matches a regular expression in `out/<test>/forbid-log.txt`;
- passes each `--emu-arg=ARG` to shadPS4 before the ELF path, e.g. `--emu-arg=-p --emu-arg=x.xml`;
- scans combined shadPS4 output for `SHADTEST`;
- saves `out/gpu_solid_rt/run.log`;
- returns 0 for guest PASS, 1 for guest FAIL, and 2 for infrastructure/no-marker failure;
- stops shadPS4 after a result marker if the frontend remains alive.

shadPS4's own host-process exit status is not used as the semantic guest result: current
shadPS4 implements the guest `exit()` as an unreachable trap (SIGTRAP), though it logs
`Exiting with status code N` first.

### Without a GPU or display (lavapipe + Xvfb)

```bash
sudo apt install -y mesa-vulkan-drivers xvfb
SHADPS4=/path/to/shadPS4/build/shadps4 \
    bash scripts/run-test-lavapipe.sh gpu_solid_rt
```

This starts a private Xvfb, selects the lavapipe Vulkan ICD and runs the same host runner.
Xvfb picks a free display (set `XVFB_DISPLAY=:N` to pin one) and reports it once it accepts
connections; the script waits for Xvfb to exit afterwards, so runs can be started back to back.
If Xvfb does not start, the script exits 2 (infrastructure failure). `XVFB_HOOK`, if set, is a
command run in the background on the same display while the test runs: `hle_ime` uses it to press
a key that closes the IME panel. `XVFB_SCREEN` sets the Xvfb screen (default
`1280x720x24`). `SDL_LOGGING` defaults to `video=debug`, so if SDL cannot connect to Xvfb the log
says `Failed to connect to the X11 display server` (`... X11 (XWayland) display server` when
`XDG_SESSION_TYPE=wayland`). Unless `SDL_VIDEO_DRIVER` is set, every run also logs `Failed to
connect to the Wayland display server`, from SDL's Wayland probe before it picks X11; that line
is expected.

### All six configurations

```bash
SHADPS4=/path/to/shadPS4/build/shadps4 bash scripts/run-matrix.sh pm4_controls
```

This runs one test with mirror and shared backing, each with readbacks Precise, Relaxed and
Disabled (the configurations of [the E1C/E3 scenario plan](docs/uma-e1c-e3-scenario-plan.md)),
through `scripts/run-test-lavapipe.sh` unless `RUNNER` names another launcher. Each run's
output is kept in `out/<test>/matrix-<backing>-<readbacks>.log`. The summary prints the
runner's exit status, the result marker and how often shadPS4 demoted shared blocks to the
mirror.

On UMA research builds of shadPS4, `SHADPS4_UMA_E0_CAPTURE=<new dir>` records every
BufferCache decision, and `scripts/census-buffer-paths.py <dir> name=<start>-<end> ...` shows
whether a guest range was served from the shared backing, the mirror or the stream buffer, or
not obtained at all. "Not obtained" is a hint, not proof: shared image sources record no event,
and the last ~250 ms of a capture can be lost when the runner stops shadPS4.

The shared-backing expectations of the E3 scenario tests assume 16 KiB BufferCache blocks, as
on lavapipe. shadPS4 sizes the blocks from the Vulkan sparse-buffer alignment, often 64 KiB on
hardware drivers, and shares a range only if every page of the blocks around it is mapped and
physically contiguous. With larger blocks, the 16-32 KiB mappings that the tests expect to be
shared fall back to the mirror, and those cases are not diagnostic; the census shows which path
they took.

## Why raw ELF

"Raw" means no PKG. The linked ELF still goes through OpenOrbis `create-fself`: shadPS4's
loader only accepts the FreeBSD-ABI `ET_SCE_*` image with `PT_SCE_*` segments, not the plain
`ET_DYN` output of `ld.lld`.

Current shadPS4 can boot such an ELF directly. In the direct-ELF path, the executable's parent
directory is mounted as `/app0`, so generated shader assets beside the ELF are available at
`/app0/assets/...`.

That removes package metadata, installation, icons, SFO/GP4 construction and package-only
support files from the first proof.

OpenOrbis PKG samples often include `libc.prx` and `libSceFios2.prx`, but current OpenOrbis
contains source for these stub/empty modules itself. They are not evidence that an extracted
Sony SDK/runtime is required. Raw ELF is preferred here because it is simpler.

## Headless / Vast.ai

Current shadPS4 has renderer-side headless concepts, but the current CLI/frontend does not
provide a practical displayless `--headless` guest-run path. A recent upstream synthetic-ELF
report reaches the loader and then fails at SDL video initialization on a host with no display.

For now, the runner refuses a Linux launch with neither `DISPLAY` nor `WAYLAND_DISPLAY`
unless `--allow-no-display` is explicitly supplied. Xvfb has been measured to work with lavapipe
(`scripts/run-test-lavapipe.sh`); it has not been measured with a hardware Vulkan driver.
`SDL_VIDEO_DRIVER=offscreen` gets past SDL init but shadPS4 then aborts in `CreateSurface`
("Presentation not supported on this platform"): its `WindowSystemType::Headless` has no surface
path yet.

A small real shadPS4 headless frontend path is a separate follow-up task, not a prerequisite for
validating the guest build itself.

## Result contract

Each test owns a semantic terminal result:

```text
SHADTEST name=<test> status=PASS ...
SHADTEST name=<test> status=FAIL reason=<reason> ...
```

The marker may be mirrored through more than one guest logging path; the host treats the first
matching terminal marker as authoritative.

## Adding a test

`scripts/build-test.sh <name>` builds `tests/<name>/Makefile`, and CI builds every test
directory that has a `Makefile`, so a new test needs no script or workflow edits.

Compute/buffer tests can share two files in [tests/common/](tests/common/):

- `guest.mk`: build rules. The test's Makefile sets `TEST` and `COMPUTE_SHADERS` and includes
  it. `src/main.c` becomes `out/<name>/<name>.elf`, and each `assets/<shader>.comp.glsl` becomes
  `out/<name>/assets/<shader>.comp.sb`. `LIBS` adds OpenOrbis stub libraries, such as
  `-lScePngDec` for the `hle_*` tests of shadPS4's HLE libraries.
- `shadtest_guest.h`: header-only guest helpers. They provide:
  - the result marker, and per-case bookkeeping that ends in one marker (`StCase`);
  - a CPU+GPU read-write Garlic direct-memory arena;
  - compute shader loading;
  - raw-buffer V#s for the [psbc resource ABI](docs/psbc-resource-abi.md);
  - one dispatch per submission, waiting on a fresh end-of-pipe label value;
  - submissions of several dispatches, DMA and raw PM4 packets (`StDcb`);
  - direct memory at chosen physical offsets, and pages from separate physical offsets mapped
    back to back.
- `shadtest_pm4.h`: raw PM4 packets OpenGNM has no emitter for: the barrier and `PFP_SYNC_ME`
  of the scenario plan's guest synchronization contract, `WRITE_DATA` and `COND_EXEC`.
  `scripts/test-pm4.sh` pins every dword on the host.

Future tests should remain small and independent. When a bug is first found in a commercial
game, the preferred long-term regression artifact is a minimized open guest reproducer rather
than a permanent dependency on the game.

## License

Code authored in this repository is MIT licensed. Third-party code remains under its upstream
license; see [THIRD_PARTY.md](THIRD_PARTY.md).
