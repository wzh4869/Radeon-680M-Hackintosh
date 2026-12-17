# Radeon 680M Hackintosh

[中文](README.md) | English

RembrandtGfx source, compatibility patches and test tools for Radeon 680M. The current test machine is a RedmiBook Pro 14 2022 with a Ryzen 7 6800H, 680M revision `02`, **2 GiB VRAM** selected through the P1111 BIOS UMA menu, SMBIOS `MacPro7,1`, running macOS Tahoe **26.7.2 / 25G332**. The current target is **4K video playback**; native Wi-Fi (AirPort_RTW89 0.7.1), battery, Metal and 4K playback work, while 8K stress remains unresolved.

This repository contains the buildable source snapshot of local **candidate 32 (`VTrimZeroFloor`)**. It is based on [RembrandtGfx from the GPD Win Max 2 project](https://github.com/caoshiyuan0211-blip/winmax2-2022-6800u-hackintosh/tree/a114bdef1d48ecf7a4672d29097af3d91eb3ff80), with the original attribution retained, and includes local adaptations, the community generic PCI revision normalisation, and the M8 video-memory access fix (see `src/RembrandtGfx/M8-PROVENANCE.md`). Other 680M machines have not been tested.

## Getting started

- **Using it on a RedmiBook**: start with the [RedmiBook repository](https://github.com/wzh4869/RedmiBook-Pro14-2022-Ryzen-Hackintosh). It contains the machine configuration and EFI assembly steps.
- **Building or modifying the driver**: follow the [source build guide](docs/build.en.md). You need files from your own 25G332 installation and matching AMD firmware. The build script downloads pinned SDK and Lilu versions.
- **Checking Metal on your current system**: use the [test tools](tools/README.en.md). They run independently of the driver build.

## Changes since candidate 23 (2026-11-11)

| Change | Result on this machine |
|---|---|
| UMA 2 GiB and hardware decode path | BIOS UMA menu set to 2G; `-rmbmmadm`, `-rmbvcn` and `-rmbshared8g` enabled; 4K playback works. The system AV1 plug-in is installed separately and is not in this repository |
| Reliability and boot guard | NVRAM safe-boot sentinel, online VCN control with `-rmbvcnguard`, orphaned VRAM reclaim (`vtrim`), SMU mailbox hardening, `doGPUPanic` suppression and disklog tail backup |
| Memory pressure and reclaim | Early trim, hopeless-retry skip, `allocstats` diagnostics, `VTrimPressureFloor` and `VTrimZeroFloor`; the pressure floor can be 0 MB. A read-only 4K check showed zero GPU recoveries and reclaim waits |
| Earlier work retained | PCI revision normalisation, Tahoe graphics entry, render command staging and two-range allocation retry |

See the [validation record](docs/validation.en.md) for scope and limits, and [evidence](evidence/README.en.md) for experiment data. This is not an 8K solution: YouTube 8K stress still shows failed/hopeless 49.8 MB decode-buffer allocations. The optional candidate 34 (4 KiB retry for fragmented 64 KiB allocations) has not been applied to the machine. Sleep/wake is not yet accepted, external displays are out of scope, and sustained H.264 encoding is not accepted. These checks do not cover every application or sustained workload.

## Repository contents

| Path | Contents |
|---|---|
| [src/RembrandtGfx](src/RembrandtGfx) | Candidate 32 driver source, version remains 0.1.0, including `M8-PROVENANCE.md` |
| [patches](patches) | `candidate32-from-upstream.patch` against the pinned upstream commit |
| [scripts](scripts) | Local input extraction, command-staging generation and build |
| [source-lock.json](source-lock.json) | Upstream, dependency, source and input hashes |
| [tools](tools/README.en.md) | Metal compute, render and large-texture readback tools |

Build output stays in local `build/`. Apple functions, the generated `command_staging.hpp`, firmware, VBIOS and prebuilt kexts are not included.

## License

The project is released under [GPL-2.0](LICENSE). Derived source retains upstream license and copyright notices; see `src/RembrandtGfx/M8-PROVENANCE.md` for the M8 reference. SDK, Lilu, firmware and other third-party materials retain their own licenses.
