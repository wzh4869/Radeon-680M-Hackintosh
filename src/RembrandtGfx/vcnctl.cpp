//
//  vcnctl.cpp: VCN boot/live mode with crash guard, ported from 660m-Metal vcn.cpp (control part).
//  The hardware hooks themselves live in smu.cpp (PMFW power + VCN/JPEG wrappers), firmware.cpp
//  (VCN firmware), probe.cpp (MMHUB ADM bit, MMHUB 2.3 VM register remap).
//
//  Control file /Users/Shared/rmb-vcn.ctl, first word: on (default, also when missing) | probe | off.
//    probe  hooks on; video properties stay hidden, so VideoToolbox keeps its software codecs.
//    on     hooks on; the accelerator keeps its video properties (VideoToolbox uses VCN).
//    off    candidate 25 behavior: no VCN firmware, no ADM bit, no VM reg remap, SMU gate wrappers
//           forward native, video properties hidden.
//  The boot mode follows the ctl at boot only. The properties follow it live (re-read every 2 s)
//  when the hooks are active: on publishes them for processes started afterwards, on -> probe/off
//  hides them again.
//  Crash guard (opt-in, -rmbvcnguard): /private/var/log/rmb-vcn.state: "pending" (fsynced) before the
//  first change of a boot and before VCN starts after an "ok"; "ok" once the boot is 90 s old and the
//  last VCN start 60 s old. A boot that finds "pending" or "blocked" and a ctl not newer than the
//  state runs as off and writes "blocked"; rewrite the ctl (e.g. `on`) to re-arm.
//  -rmbnovcnfix: no thread, boot mode off. Safe boot (sentinel): candidate 25 behavior (On for the
//  hooks, old SMU gate wrapper; display.cpp keeps the candidate 25 video-property path).
//

#include "rmb.hpp"
#include <IOKit/IOLib.h>
#include <kern/thread.h>

namespace {

constexpr const char *CtlPath = "/Users/Shared/rmb-vcn.ctl";
constexpr const char *StatePath = "/private/var/log/rmb-vcn.state";
constexpr uint32_t MmSeg1 = 0x1A000;  // yellow_carp_offset.h MMHUB_BASE segment 1
constexpr uint32_t GcSeg0 = 0x1260;   // GC segment 0 (GCMC_VM_FB_LOCATION for comparison)

enum Mode : uint8_t { Off, Probe, On };
const char *const ModeName[] {"off", "probe", "on"};

// Boot decision: 0 = not yet, 1 = requested by a hook, 2 = made.
volatile uint8_t gDecision;
volatile uint8_t gBootMode = Off;  // hooks: this boot only
volatile uint8_t gLiveMode = Off;  // ctl as last read (video properties)
volatile bool gThreadUp, gStateOk, gForceOff, gGuard;
volatile uint64_t gLastStartMs;
volatile uint32_t gStarts, gFwServed, gHwInits, gGateCalls, gPowerFails;

uint64_t nowMs() {
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000;
}

uint8_t parseMode(const char *s) {
	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
		s++;
	auto word = [&](const char *w) {
		size_t n = strlen(w);
		return !strncmp(s, w, n) && (!s[n] || s[n] == ' ' || s[n] == '\t' || s[n] == '\n' || s[n] == '\r');
	};
	return word("on") ? On : word("probe") ? Probe : Off;
}

bool pendingOrBlocked(const char *st) { return !strncmp(st, "pending", 7) || !strncmp(st, "blocked", 7); }

// Runs in the vcn thread (file I/O never in a hook's context).
void decide() {
	char ctl[64], st[160], line[224];
	int64_t ctlT = 0, stT = 0;
	bool haveCtl = rmbFileRead(CtlPath, ctl, sizeof(ctl), &ctlT);
	bool haveSt = rmbFileRead(StatePath, st, sizeof(st), &stT);
	uint8_t mode = haveCtl ? parseMode(ctl) : On;  // hardware video hooks on unless the ctl says otherwise
	if (__atomic_load_n(&gForceOff, __ATOMIC_ACQUIRE)) {  // a hook already ran as off: no mixed boot
		LOG("vcn: a hook timed out before the decision, off for this boot");
		mode = Off;
	}
	gLiveMode = mode;
	gGuard = checkKernelArgument("-rmbvcnguard");
	if (gGuard && mode != Off && haveSt && pendingOrBlocked(st) && !(ctlT > stT)) {
		for (char *p = st; *p; p++)
			if (*p == '\n')
				*p = 0;
		if (strncmp(st, "blocked", 7)) {
			snprintf(line, sizeof(line), "blocked: the last VCN state never reached ok (%.120s)\n", st);
			rmbFileWrite(StatePath, line);
		}
		LOG("vcn: BLOCKED (state '%.120s'), running as off; rewrite %s to re-arm", st, CtlPath);
		mode = Off;
		gLiveMode = Off;
	}
	if (gGuard && mode != Off) {
		snprintf(line, sizeof(line), "pending: %s boot (VCN firmware, MMHUB 2.3 tables, PMFW VCN power)\n", ModeName[mode]);
		if (!rmbFileWrite(StatePath, line)) {
			LOG("vcn: cannot write %s, staying off", StatePath);
			mode = Off;
			gLiveMode = Off;
		}
	}
	gBootMode = mode;
	LOG("vcn: boot mode %s (ctl %s, crash guard %s)", ModeName[mode], haveCtl ? ModeName[parseMode(ctl)] : "missing",
		gGuard ? "on (-rmbvcnguard)" : "off");
	__atomic_store_n(&gDecision, 2, __ATOMIC_RELEASE);
}

void forceOff(const char *why) {
	__atomic_store_n(&gBootMode, Off, __ATOMIC_RELEASE);
	__atomic_store_n(&gDecision, 2, __ATOMIC_RELEASE);
	LOG("vcn: %s, off", why);
}

// HLib hooks: ask the thread for the decision and wait for it (<= 5 s; off if the thread never answers).
uint8_t bootModeWait() {
	if (safeBoot())
		return On;
	if (__atomic_load_n(&gDecision, __ATOMIC_ACQUIRE) == 2)
		return __atomic_load_n(&gBootMode, __ATOMIC_ACQUIRE);
	uint8_t expected = 0;
	__atomic_compare_exchange_n(&gDecision, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	for (int i = 0; i < 500 && gThreadUp && __atomic_load_n(&gDecision, __ATOMIC_ACQUIRE) != 2; i++)
		IOSleep(10);
	if (__atomic_load_n(&gDecision, __ATOMIC_ACQUIRE) != 2) {
		__atomic_store_n(&gForceOff, true, __ATOMIC_RELEASE);
		__atomic_store_n(&gBootMode, Off, __ATOMIC_RELEASE);
		__atomic_store_n(&gDecision, 2, __ATOMIC_RELEASE);
		LOG("vcn: no boot decision (thread %s), off", gThreadUp ? "slow" : "missing");
		return Off;
	}
	return __atomic_load_n(&gBootMode, __ATOMIC_ACQUIRE);
}

void mmhubDump23(const char *why) {
	auto mm = [](uint32_t off) { return mmioRead(MmSeg1 + off); };
	LOG("vcn: MMHUB 2.3 %s: FB %x-%x (GC %x-%x) off %x AGP %x/%x/%x SYS %x-%x L1_TLB %x L2 %x/%x/%x FAULT %x/%x",
		why, mm(0x8ec), mm(0x8ed), mmioRead(GcSeg0 + 0x16fc), mmioRead(GcSeg0 + 0x16fd), mm(0x8d7), mm(0x8ee),
		mm(0x8ef), mm(0x8f0), mm(0x8f1), mm(0x8f2), mm(0x8f3), mm(0x700), mm(0x701), mm(0x702), mm(0x708), mm(0x70c));
	for (uint32_t v = 0; v < 16; v++) {
		uint32_t cntl = mm(0x740 + v);
		if (cntl & 1)
			LOG("vcn:   MM ctx %u CNTL %x base %x%08x start %x%08x end %x%08x", v, cntl, mm(0x941 + 8 * v),
				mm(0x940 + 8 * v), mm(0x943 + 8 * v), mm(0x942 + 8 * v), mm(0x945 + 8 * v), mm(0x944 + 8 * v));
	}
}

void vcnThread(void *, wait_result_t) {
	gThreadUp = true;
	if (safeBoot()) {
		// Safe boot = candidate 25 behavior: firmware, ADM bit and remap on, old SMU gate wrapper;
		// display.cpp takes its old video-property path.
		__atomic_store_n(&gBootMode, On, __ATOMIC_RELEASE);
		__atomic_store_n(&gLiveMode, On, __ATOMIC_RELEASE);
		__atomic_store_n(&gDecision, 2, __ATOMIC_RELEASE);
		LOG("vcn: safe boot: candidate 25 VCN behavior for this boot");
		return;
	}
	// Decide when a hook asks (HWLibs/novcn reach this ~28 s into the boot, long after the Data volume is
	// mounted) or, with no hook at all, at 240 s.
	while (__atomic_load_n(&gDecision, __ATOMIC_ACQUIRE) == 0 && nowMs() < 240000)
		IOSleep(20);
	decide();
	char buf[64], line[224];
	int64_t ctlT = 0;
	rmbFileRead(CtlPath, nullptr, 0, &ctlT);
	bool dumped = false;
	uint32_t startsSeen = 0;
	uint64_t lastCtl = nowMs();
	for (;;) {
		IOSleep(20);
		uint64_t now = nowMs();
		if (gBootMode != Off && gGuard) {
			uint32_t starts = __atomic_load_n(&gStarts, __ATOMIC_ACQUIRE);
			if (starts != startsSeen && __atomic_load_n(&gStateOk, __ATOMIC_ACQUIRE)) {
				snprintf(line, sizeof(line), "pending: %s, VCN started (%u starts)\n", ModeName[gBootMode], starts);
				rmbFileWrite(StatePath, line);
				__atomic_store_n(&gStateOk, false, __ATOMIC_RELEASE);
			}
			startsSeen = starts;
			uint64_t last = __atomic_load_n(&gLastStartMs, __ATOMIC_ACQUIRE);
			if (!__atomic_load_n(&gStateOk, __ATOMIC_ACQUIRE) && now >= 90000 && (!last || now - last >= 60000)) {
				snprintf(line, sizeof(line),
					"ok: %s, firmware served %u, vcn_hw_init %u, VCN starts %u, power %s/%s, gate calls %u, "
					"power failures %u\n",
					ModeName[gBootMode], gFwServed, gHwInits, starts, smuVcnPowered() ? "up" : "gated",
					smuJpegPowered() ? "up" : "gated", gGateCalls, gPowerFails);
				if (rmbFileWrite(StatePath, line)) {
					__atomic_store_n(&gStateOk, true, __ATOMIC_RELEASE);
					LOG("vcn: %s", line);
				}
			}
		}
		if (gBootMode != Off && !dumped && now >= 75000) {
			dumped = true;
			mmhubDump23("75 s");
		}
		if (now - lastCtl < 2000)
			continue;
		lastCtl = now;
		int64_t t = 0;
		bool have = rmbFileRead(CtlPath, nullptr, 0, &t);
		if (have ? t == ctlT : !ctlT)
			continue;
		ctlT = have ? t : 0;
		uint8_t mode = have && rmbFileRead(CtlPath, buf, sizeof(buf), nullptr) ? parseMode(buf) : On;
		uint8_t was = gLiveMode;
		gLiveMode = mode;
		if (gBootMode == Off) {
			LOG("vcn: ctl now %s; firmware/MMHUB/power were off at boot, takes effect at the next boot", ModeName[mode]);
			continue;
		}
		if ((mode == On) != (was == On)) {
			LOG("vcn: ctl %s -> %s, %s the video properties", ModeName[was], ModeName[mode], mode == On ? "publishing" : "hiding");
			vcnVideoProps(mode == On);
		}
	}
}

}  // namespace

void vcnCtlStart() {
	if (!vcnPrepOn())
		return;
	if (checkKernelArgument("-rmbnovcnfix")) {
		forceOff("-rmbnovcnfix");
		return;
	}
	thread_t t;
	if (kernel_thread_start(vcnThread, nullptr, &t) == KERN_SUCCESS)
		thread_deallocate(t);
	else
		forceOff("no thread");
}

uint8_t vcnBootMode() { return bootModeWait(); }

const char *vcnModeName(uint8_t mode) { return mode <= On ? ModeName[mode] : "?"; }

bool vcnShowVideo() { return bootModeWait() != Off && __atomic_load_n(&gLiveMode, __ATOMIC_ACQUIRE) == On; }

uint32_t vcnNoteStart() {
	uint32_t n = __atomic_add_fetch(&gStarts, 1, __ATOMIC_ACQ_REL);
	__atomic_store_n(&gLastStartMs, nowMs(), __ATOMIC_RELEASE);
	for (int i = 0; i < 100 && gThreadUp && __atomic_load_n(&gStateOk, __ATOMIC_ACQUIRE); i++)
		IOSleep(10);
	return n;
}

void vcnNoteFwServed() { __atomic_add_fetch(&gFwServed, 1, __ATOMIC_ACQ_REL); }
void vcnNoteHwInit() { __atomic_add_fetch(&gHwInits, 1, __ATOMIC_ACQ_REL); }
void vcnNotePowerFail() { __atomic_add_fetch(&gPowerFails, 1, __ATOMIC_ACQ_REL); }
void vcnNoteGateCall() { __atomic_add_fetch(&gGateCalls, 1, __ATOMIC_ACQ_REL); }
