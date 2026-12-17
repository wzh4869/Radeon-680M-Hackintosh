# GPU validation record

[简体中文](validation.zh-CN.md) · [Back to project overview](../README.en.md)

As of **2026-12-17**, the RedmiBook runs **candidate 32 `VTrimZeroFloor`** (Tahoe GPU binary SHA-256 `f393f9d094f3457cb27a9f1a3453eb92e0457dccc3aaaf64ecfe079be462ed0b`) on macOS Tahoe **26.7.2 / 25G332** with SMBIOS `MacPro7,1`. The current target is **4K video playback**; 4K works, while 8K stress remains unresolved. This record separates real-device observations, offline build/focused checks, and untested scope.

## Current tested environment

| Area | Environment |
|---|---|
| Device | RedmiBook Pro 14 2022, Ryzen 7 6800H / Radeon 680M |
| OS | macOS Tahoe 26.7.2 / 25G332 |
| SMBIOS | MacPro7,1 |
| VRAM | 2 GiB selected through the P1111 BIOS UMA menu; earlier 512 MiB results are historical |
| Internal display | 2560 × 1600, 1280 × 800 HiDPI, 120 Hz |
| Wi-Fi | Native AirPort_RTW89 0.7.1 (separate from this repository) |
| Candidate 32 | `-rmbmmadm -rmbvcn -rmbshared8g`, with `-rmbcmdstaging`, `-rmballoclow`, `-rmballocboth` and others; `vtrim` pressure floor 0 MB |
| Video | Hardware decode enabled; 4K playback works; the system AV1 plug-in is installed separately and is not in this repository |

120 Hz is the display mode, not a guaranteed 120 FPS desktop rate. Sleep/wake (especially on battery), external displays, 8K stress, sustained H.264 encoding and other 680M machines have not been accepted.

## Candidate 32 source and build checks

Data is in [candidate32-20261216.json](../evidence/candidate32-20261216.json). Relative to the 2026-11-27 baseline and candidate 31, the public snapshot has seven modified files (`disklog.cpp`, `display.cpp`, `firmware.cpp`, `kern_start.cpp`, `probe.cpp`, `rmb.hpp`, `smu.cpp`) and three added sources (`sentinel.cpp`, `vcnctl.cpp`, `vtrim.cpp`), plus `M8-PROVENANCE.md` and `shared_budget.hpp`. The generated `command_staging.hpp` comes from local Apple function bytes and is not published.

| Check | Result |
|---|---|
| Public source export | 33 files match `source-lock.json`; `evidence/verify.py` also checks these hashes |
| Independent compile and link | `scripts/build_rembrandt.py` compiles 19 C++ units (including `sentinel`, `vcnctl`, `vtrim`), `info.c`, `fw.s` and `plugin_start.cpp` into the x86_64 kext |
| Binary | SHA-256 `f393f9d0…`, Mach-O UUID `E684FE0C-57E8-3281-9A8A-04BD6D06BF0E` |
| Focused test | `test_vcn_vm.cpp` passes under ASan/UBSan (complete table, three bases, layout diagnostics, context2/engine6, bounds and mismatch refusal) |
| Kernel imports | Nine imports added versus the upstream baseline, none removed, all exported by 25G332 (`imports_not_exported` is empty) |
| Config validation | `ocvalidate` matches the upstream OpenCore 1.0.5 config and reports only the three pre-existing `HideVerbose` schema warnings |
| Changed files | Only `RembrandtGfx-Tahoe.kext/Contents/MacOS/RembrandtGfx` changed in the 87-file EFI manifest; `config.plist` matches the upstream config and is outside this public source build |

## Candidate 32 real-device read-only results

- At application on 2026-12-17, all 87 EFI files passed SHA-256 checks; build 25G332 was kept, the internal ESP was not written, and NVRAM was not reset. Boot logs confirmed the sentinel, VCN on/hooks, `vtrim`, `pressure floor 0 MB` and allocstats markers; `recoveryCount` and `evictionWait` were 0.
- Short synthetic load and Metal functional probes passed; a 240-cycle VRAM churn probe had no allocation/command/readback failures and `recoveryCount=0`.
- A read-only health check during 4K playback at 10:31 on 2026-12-17 showed load 0.53/0.91/2.14, no new panic or diagnostic reports, `allocstats` 15 large calls / 0 failures over the last 60 seconds, `recovery 0 / wait 0`, and working `en0` networking.
- These are short/read-only observations. Desktop FPS was not measured, and subjective stutter is not established as completely solved; lock-screen aerial wallpapers and similar high-pressure scenarios are outside the current 4K target.

## Candidate 32 mechanisms

- **M8 video-memory access**: with `-rmbmmadm` on Darwin 25 and existing `-rmbvcnprep`, the ADM control bit is set after MMHUB init and after decode commands. It references the pinned youngminz/m8-hackintosh commit and retains GPL-2.0 attribution (see `src/RembrandtGfx/M8-PROVENANCE.md`).
- **Reliability**: the NVRAM safe-boot sentinel `rmbgfx-safe` (cleared after 60 seconds) guards recovery from abnormal boots; online VCN mode with the `-rmbvcnguard` guard; SMU mailbox hardening and VCN/JPEG power hooks; `doGPUPanic` suppression; and disklog tail backup before 32 MB truncation.
- **`vtrim` reclaim**: reclaims orphaned VRAM once graphics views are gone. Candidate 32 sets the pressure floor to 0 MB and allows `orphan` to reach 0 under pressure; logs record passes, reclaimed size, lock hold, busy/skipped counters and more. Candidates 27–31 validated early start, hopeless-retry skip, `allocstats` diagnostics and the pressure floor; candidate 32 is the deployed baseline.
- **Shared budget (`-rmbshared8g`)**: pairs with the M8 and 2 GiB UMA path to coordinate the system-memory budget with VRAM reclaim; it is not Apple plug-in code in this repository.

## Limits and untested scope

- **8K**: YouTube 8K stress still logs failed 49.8 MB VTDecoder requests (a 7680×4320 NV12 output buffer) and `hopeless` records. UMA 2 GiB substantially reduced pressure but does not solve 8K. Optional candidate 34 (4 KiB retry for fragmented 64 KiB failures) is prepared locally only and has not been applied.
- **Encoding**: historical candidate 18 H.264 1080p encoding caused GPU recovery and a frozen desktop and was withdrawn. After M8/power hooks, short hardware decode/encode probes passed, but sustained and 4K encoding remain unaccepted.
- **Sleep/wake**: AC and battery sleep policy is set (AC `sleep=0`, battery `sleep=1`), but battery sleep/wake networking has not been tested; external displays are out of scope.
- **AV1 plug-in**: the mounted `AV1AMDDecoder` is deployed separately. An optional reference-reclaim version is a local offline evaluation only, not applied and not in this repository.

## History: candidate 23 (2026-11-11)

Candidate 23 belongs to the fixed 512 MiB era: PCI revision normalisation, Tahoe entry adaptation, render command staging and two-range allocation passed basic compute, rendering, texture-sample and window checks (1,024 compute values, 1,024 rendered pixels, 480 large-texture samples). Hardware video was disabled then; the withdrawn candidate 18 H.264 1080p failure remains recorded in [vcn-withdrawn-20261110.json](../evidence/vcn-withdrawn-20261110.json). Sanitized candidate 23 data is in [candidate23-20261111.json](../evidence/candidate23-20261111.json), and render-staging data is in [render-command-staging-20261110.json](../evidence/render-command-staging-20261110.json). Detailed window and microbenchmark notes remain in git history. Candidate 26 and later re-enabled hardware decode and moved to UMA 2 GiB, so the old blanket "hardware video remains disabled" statement no longer applies.

## Build, focused checks and public scope

`tests/check_export.py` checks the 33 public files against [source-lock.json](../source-lock.json) and checks the generated header when `--generated-header` is supplied. `python3 evidence/verify.py` checks historical arithmetic, candidate 32 public source hashes and tool source hashes. Public tool and Apple M4 control records are in [tool-control-20261111.json](../evidence/tool-control-20261111.json) and [tool-source-provenance.json](../evidence/tool-source-provenance.json).

Original Apple function bytes, full code pages, firmware, VBIOS, private SMBIOS and raw logs are excluded from repository uploads. This repository publishes source, patches, build entry points and sanitized results; check public data with `evidence/verify.py`.
