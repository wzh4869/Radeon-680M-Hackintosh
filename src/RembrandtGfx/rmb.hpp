//
//  RembrandtGfx shared declarations.
//

#pragma once

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <mach/kmod.h>

// Kernel printf reaches the serial port (boot-arg serial=3) for the whole boot; IOLog stops being
// mirrored there once os_log takes over, and kprintf only works early.
extern "C" int printf(const char *fmt, ...) __printflike(1, 2);
#define LOG(fmt, ...) printf("RembrandtGfx: " fmt "\n", ##__VA_ARGS__)
// -rmbverbose: bulk bring-up tracing (DAL log, DAL write log, DMUB ring dumps, register
// snapshots). Off by default: ~1 MB of synchronous serial printf slows the whole boot.
bool rmbVerbose();
inline bool vcnPrepOn() {
	return getKernelVersion() == 25 && checkKernelArgument("-rmbvcnprep");
}
void vcnAdmRouteHWLibs(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
void safeModesLog();
// display.cpp: inject one DMUB inbox command (reply = slot contents after the fw consumed it); DAL link of the
// external DP/HDMI stream (0 = none).
bool dmubInjectCmd(const uint32_t *cmd, uint32_t *reply);
uint32_t extLink();

// Generic six-argument shape: SysV passes the first six integer args in registers, so wrapping
// a function with fewer args this way is safe.
using Fn6 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

// GPU register aperture (BAR5, 512 KB), mapped on first use. Offsets are dword indices.
uint32_t mmioRead(uint32_t reg);
void mmioWrite(uint32_t reg, uint32_t value);
void applyGcGolden();
void haltGfxEngines(const char *why);
void smuExitReset(const char *tag);
void startGoldenGuard();
void diskLogStart(KernelPatcher &patcher);
void diskLogSleep(bool sleeping);
// Between WillSleep and wake: true. diskLogSync writes the log out now (waits ≤ ms).
bool diskLogSleeping();
// Sleep entry as a priority sleep/wake client sees it: WillSleep from full wake, but from dark
// wake only a capability change that drops the CPU (no WillSleep; 10-27 BM run: USB4 SLP, KIQ
// skip and wakepost all missed). S3 resume into dark wake = capability change that brings the CPU
// back, with no HasPoweredOn until full wake.
inline bool cpuCapChange(UInt32 type, void *arg, bool gain) {
	auto p = static_cast<const IOPMSystemCapabilityChangeParameters *>(arg);
	if (type != kIOMessageSystemCapabilityChange || !p)
		return false;
	if (!(p->changeFlags & (gain ? kIOPMSystemCapabilityDidChange : kIOPMSystemCapabilityWillChange)))
		return false;
	bool from = p->fromCapabilities & kIOPMSystemCapabilityCPU, to = p->toCapabilities & kIOPMSystemCapabilityCPU;
	return gain ? !from && to : from && !to;
}
inline bool sleepEntering(UInt32 type, void *arg) {
	return type == kIOMessageSystemWillSleep || cpuCapChange(type, arg, false);
}
// WillSleep..startKIQ/wake: Apple's KIQ submits fail at once instead of waiting 5 s on the MEC.
extern volatile bool gKiqSleepSkip;
void diskLogSync(unsigned ms);
void syncSdmaAddrConfig(const char *when);
void dmubPollerStart();
void dmubResetForLoad();
void inboxReset();
// VBIOSSMC (Rembrandt display SMU mailbox) message; returns the response, arg reg holds the granted value.
uint32_t vbiosSmcSend(uint32_t msg, uint32_t param);
void edpPanelPowerLost();
// System shutdown/sleep is coming: let DAL turn the eDP panel off for real (nullptr: stop).
void edpAllowPowerOff(const char *why);
// Send the panel power-off DAL sent earlier (and we NULLed) ourselves, before shutdown resets the GPU.
void edpPowerOffNow(const char *why);
// Post-S3: re-trigger a panel connect if WindowServer leaves the display on with no OTG running.
extern bool gWakeWatchArmed;
extern bool gWakePost;  // kern_start.cpp: force VBIOS POST at the next power_up_event
void panelWakeWatch();
void panelRetrain();
// PWRSEQ0 long-S3 death diagnostics (display.cpp): boot snapshot, arm after wake vbs_post, poll from dmub poller.
void pwrseqDiagBoot();
void pwrseqWakeArm();
void pwrseqWakeTick();
// eDP link watchdog (display.cpp): checks the sink's lane lock over AUX0 every 2 s, CPU retrain if lost.
void edpLinkWatchStart();
void auxDalTouch(uint32_t hw);
extern bool gEdpLinkPause;
extern volatile bool gEdpLinkKick;
// Ring of the last DAL register writes (reg = DAL index, hw = real index), for post-mortems.
void traceWrite(uint32_t reg, uint32_t hw, uint32_t val);
void traceDump(const char *why);
// eDP PHY A register block (RDPCSTX0_RDPCS_TX_CNTL, dword index); reads 0 while the PHY is gated.
constexpr uint32_t PhyA = 0x5df0;
// -rmbphypoll: CPU reads of RDPCSTX0 around every DAL access and every poller tick. Off by default:
// the RDPCS bus is shared with the DMUB firmware's PHY CR accesses (Linux never reads it from the CPU),
// and a cold PHY (S3 wake) died right after one of these reads.
bool phyPollOn();
// RDPCSTX0 for log lines: the real value with -rmbphypoll, else 0xeeeeeeee (not read).
uint32_t phyPeek();
// AppleGraphicsDeviceControl load address (its __TEXT), for AGDC statics.
void displaySetAgdcBase(mach_vm_address_t base);
void displayRoute(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
// AppleBacklight (AppleIntelPanelA under PNLF): panel table so it publishes "brightness".
void displayRouteBacklight(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
bool mmioAvailable();
uint32_t gpuPciIDForAccelerator(IOService *accelerator);
// Disable + drain the IH rings left running by a previous VM run (INTx stuck asserted otherwise).
void quiesceIh(const char *why);
void ihQuiesceAtBoot();
int gpuIrqState(char *buf, int n);
// get-wptr wrapper: calls, IH ring entries clflushed, entries that were stale in the CPU cache.
void ihFlushStats(uint32_t &calls, uint32_t &entries, uint32_t &stale);
// IH entries seen by the ihflush wrapper: per client id (low 5 bits) and DCE (client 4) per src id.
extern volatile uint32_t gIhClient[32], gIhDceSrc[256];
// NVMe + xHCI controllers (saved at PCI publish): PCI status and MSI / MSI-X target CPU + vector.
int pciIrqTargets(char *buf, int n);
// Line logged AND kept for the disk-stall panic text, which prints the kept lines first (the
// NVRAM panic record holds only ~2.5 KB, newest-lines selection cut the decisive ones before).
void panicKeep(const char *fmt, ...) __printflike(1, 2);
// Panic at once with the kept lines first ("disk log write stuck 0 s" header).
[[noreturn]] void keepPanic();
// Register write seen by our hooks; recorded only on CPU 0 inside the eoi0 window.
void eoi0Note(uint32_t reg, uint32_t val);
// 64-bit read from CPU-visible VRAM (BAR0) at a VRAM offset; ~0 if unavailable.
uint64_t vramRead64(uint64_t off);
// 32-bit write to CPU-visible VRAM (BAR0 window only).
bool vramWrite32(uint64_t off, uint32_t value);

// SMU 13.0.1 shim: replaces HWLibs' SMU SWIP entry points (sw_init/hw_init/hw_exit/sw_exit).
void smuRoute(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

// GC firmware substitution (Navi 23 microcode descriptors -> embedded Rembrandt images).
void firmwareRoute(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

// VRAM probes (framebuffer memory size, accelerator AMDHWMemory).
void probeRouteFramebuffer(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
void probeRouteAccel(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

// GCVM fault watchdog (logs page-table walks for new faults).
void vmWatchStart();
// -rmbnosubmit: page-table / IH address census against the kernel RAM map (bare-metal stray DMA hunt).
void ptScanInit(KernelPatcher &patcher);
void ptScan(const char *why);
void ptScanVmid(uint32_t vmid, bool quietIfSame = false);
uint64_t ptVmidBase(uint32_t vmid);
void mmhubDump(const char *why);  // 0 when the context is disabled
void gartCensus(const char *when);
// Save the GART at S3 entry; on wake put back PTEs that were valid then and are zero now.
void gartSave();
// Carve-out hashes across S3 (vramcrc.cpp): tags sleep, psp-sleep, wake start, after vbs_post, dark wake,
// full wake; vramCrcTrack keeps pipe 0 cursor/scanout addresses while the panel is on.
void vramCrcStep(const char *tag);
void vramCrcTrack();
void gartRestore(const char *when);

// Drops the vmware-svga IONDRVFramebuffer's system-sleep veto (guest ACPI S3).
void sleepRoute(KernelPatcher &patcher);
void usb4SleepStart();
void umdRoute(KernelPatcher &patcher);
void nvCopyPatch(mach_vm_address_t address, size_t size);  // nvcopy.cpp: NullMoth copy loop

// disklog.cpp: small file helpers shared by the ctl files and the boot sentinel.
bool rmbFileRead(const char *path, char *buf, size_t n, int64_t *mtime);
bool rmbFileWrite(const char *path, const char *s);

// sentinel.cpp: NVRAM boot sentinel `rmbgfx-safe`. Armed before bring-up, cleared 60 s later (or at
// the next boot when the previous one died early). safeBoot(): this boot follows the crash -> the
// driver falls back to the candidate 25 behavior (no VCN hooks, no VRAM trim, old video hiding).
void sentinelStart();
bool safeBoot();

// kern_start.cpp: head of the kernel kmod list (resolved from the kernel's `_kmod` symbol).
kmod_info_t *rmbKmodList();
// probe.cpp: AMDHWMemory::enableAllocations succeeded (VRAM heap published).
extern volatile bool gHwAllocationsEnabled;
// vtrim.cpp: background trim of the reusable orphaned VRAM cache (IOAcceleratorFamily2).
void vramTrimStart();

// vcnctl.cpp: VCN boot/live mode with crash guard (off / probe / on, /Users/Shared/rmb-vcn.ctl,
// state /private/var/log/rmb-vcn.state). Off = candidate 25 (VCN firmware, MMHUB ADM, VM table
// remap and video properties all off); probe = hooks on, video properties hidden; on = hooks on and
// video properties kept. Safe boot: candidate 25 VCN behavior.
enum : uint8_t { VcnOff = 0, VcnProbe = 1, VcnOn = 2 };
void vcnCtlStart();
uint8_t vcnBootMode();
const char *vcnModeName(uint8_t mode);
bool vcnShowVideo();
uint32_t vcnNoteStart();
void vcnNoteFwServed();
void vcnNoteHwInit();
void vcnNotePowerFail();
void vcnNoteGateCall();
// smu.cpp state for the vcnctl state line.
bool smuVcnPowered();
bool smuJpegPowered();
// display.cpp: publish (VCN on) or hide the accelerator's video properties at runtime.
void vcnVideoProps(bool show);
