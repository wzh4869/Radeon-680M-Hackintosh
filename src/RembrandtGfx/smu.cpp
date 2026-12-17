//
//  SMU shim. HWLibs' SMU SWIP only knows SMU 9.0/11.0 (dGPU PowerPlay, VBIOS pptables). The 680M
//  has SMU 13.0.1, which already runs and manages clocks/power on its own. We replace the SWIP
//  entry points: init succeeds, the ops table is logging stubs that report success, and we send
//  the few PMFW messages that matter ourselves (message IDs: Linux smu_v13_0_1_ppsmc.h, MIT).
//
//  Mailbox hardening and the VCN/JPEG power state machine are ported from 660m-Metal (Rembrandt660M):
//    - one lock around every request/response exchange; only whitelisted PMFW message IDs of this
//      shim ever reach the mailbox; a timeout or unexpected response poisons the mailbox for the rest
//      of the boot instead of talking to a wedged PMFW again; 0xffffffff reads are not a response;
//    - Phw_SwSmu_PowerGateVcn/Jpeg: Rembrandt has one VCN/JPEG instance; ungating asks PMFW for
//      PowerUpVcn 0x07 / PowerUpJpeg 0x22 (argument 0), gating for PowerDownVcn 0x06 / 0x21;
//      VCN instance 1 (Navi 2x table) is ignored instead of powering the only VCN down;
//    - _vcn_hw_init powers VCN+JPEG up first (Linux smu_hw_init does), _vcn_start_queue powers them up
//      if a previous stop gated them, then runs native.
//  Mode off (vcnctl.cpp) forwards the gate natively; hw_init/start_queue are not touched. Safe boot
//  (sentinel.cpp) uses the candidate 25 wrapper (PowerGateVcn only, old state machine).
//

#include "rmb.hpp"
#include <IOKit/IOLib.h>

namespace {

// MP1 mailbox (Linux smu_v13_0_set_smu_mailbox_registers): MP1 seg0 0x16000 + C2PMSG_66/82/90.
constexpr uint32_t MP1Base = 0x16000;
constexpr uint32_t RegMsg = MP1Base + 0x282, RegArg = MP1Base + 0x292, RegResp = MP1Base + 0x29a;
IOLock *gMailboxLock;
bool gMailboxPoisoned;
bool gSmuHwReady;
bool gVcnDpmEnabled;
volatile bool gVcnUp, gJpegUp;
mach_vm_address_t orgPowerGateVcn, orgPowerGateJpeg, orgVcnHwInit, orgVcnStartQueue;

enum : uint32_t {
	PPSMC_MSG_TestMessage = 0x01,
	PPSMC_MSG_GetSmuVersion = 0x02,
	PPSMC_MSG_GetEnabledSmuFeatures = 0x12,
	PPSMC_MSG_GfxDeviceDriverReset = 0x11,
	PPSMC_MSG_DisallowGfxOff = 0x1A,
	PPSMC_MSG_PowerDownVcn = 0x06,
	PPSMC_MSG_PowerUpVcn = 0x07,
	PPSMC_MSG_PowerDownJpeg = 0x21,
	PPSMC_MSG_PowerUpJpeg = 0x22,
};

bool allowedMsg(uint32_t msg) {
	switch (msg) {
	case PPSMC_MSG_TestMessage:
	case PPSMC_MSG_GetSmuVersion:
	case PPSMC_MSG_GetEnabledSmuFeatures:
	case PPSMC_MSG_GfxDeviceDriverReset:
	case PPSMC_MSG_DisallowGfxOff:
	case PPSMC_MSG_PowerDownVcn:
	case PPSMC_MSG_PowerUpVcn:
	case PPSMC_MSG_PowerDownJpeg:
	case PPSMC_MSG_PowerUpJpeg:
		return true;
	default:
		return false;
	}
}

bool waitResp(uint32_t &resp, int ms = 1000) {
	if (ms <= 0 || ms > 5000)
		return false;
	for (int i = 0; i < ms * 100; i++) {
		resp = mmioRead(RegResp);
		if (resp == 0xffffffffu)
			return false;
		if (resp)
			return true;
		IODelay(10);
	}
	return false;
}

// Returns the PMFW response (1 = OK); the response argument is read back into arg when OK.
// Caller holds gMailboxLock. A timeout or a response outside the known reject codes poisons the
// mailbox for the rest of the boot (a wedged PMFW must not be poked again by every later request).
uint32_t sendMsgUnlocked(uint32_t msg, uint32_t &arg, int ms) {
	if (gMailboxPoisoned || !allowedMsg(msg))
		return 0;
	uint32_t resp;
	if (!waitResp(resp)) {
		LOG("smu: mailbox busy before msg %#x", msg);
		return 0;
	}
	mmioWrite(RegResp, 0);
	mmioWrite(RegArg, arg);
	mmioWrite(RegMsg, msg);
	if (!waitResp(resp, ms)) {
		gMailboxPoisoned = true;
		LOG("smu: msg %#x timed out after %d ms, mailbox poisoned for this boot", msg, ms);
		return 0;
	}
	if (resp == 1) {
		arg = mmioRead(RegArg);
	} else if (resp != 0xff && resp != 0xfe && resp != 0xfd && resp != 0xfc) {
		gMailboxPoisoned = true;
		LOG("smu: msg %#x unexpected response %#x, mailbox poisoned for this boot", msg, resp);
	}
	return resp;
}

uint32_t sendMsg(uint32_t msg, uint32_t &arg, int ms = 1000) {
	if (!gMailboxLock)
		return 0;
	// PowerPlay requests, the reset and VCN power share one SMU request/response mailbox.
	IOLockLock(gMailboxLock);
	auto result = sendMsgUnlocked(msg, arg, ms);
	IOLockUnlock(gMailboxLock);
	return result;
}

// --- VCN / JPEG power (normal mode) ----------------------------------------------------------------------

// HWLibs may reach VCN hw init before the SMU session is live (SMU hw init ~0.3 s later); the mailbox
// before that times out and would poison it, so wait (<= 3 s) for smu_hw_init to finish.
void waitSmuHwReady(unsigned ms) {
	for (unsigned waited = 0; !__atomic_load_n(&gSmuHwReady, __ATOMIC_ACQUIRE) && waited < ms; waited += 20)
		IOSleep(20);
}

bool setVcnPower(bool vcn, bool up, const char *why) {
	if (!gMailboxLock)
		return false;
	if (up)
		waitSmuHwReady(3000);
	IOLockLock(gMailboxLock);
	volatile bool &state = vcn ? gVcnUp : gJpegUp;
	bool ok = true;
	if (state != up) {
		uint32_t msg = vcn ? (up ? PPSMC_MSG_PowerUpVcn : PPSMC_MSG_PowerDownVcn)
		                   : (up ? PPSMC_MSG_PowerUpJpeg : PPSMC_MSG_PowerDownJpeg);
		uint32_t arg = 0;
		uint32_t r = sendMsgUnlocked(msg, arg, 1000);
		ok = r == 1;
		if (ok)
			state = up;
		else
			vcnNotePowerFail();
		LOG("vcn: %s %s (%s): PMFW msg %#x -> %#x", vcn ? "VCN" : "JPEG", up ? "power up" : "power down", why, msg, r);
	}
	IOLockUnlock(gMailboxLock);
	return ok;
}

// --- candidate 25 gate wrapper (safe boot) ----------------------------------------------------------------

uint32_t nativePowerGateVcn(uint64_t self, uint32_t gate, uint32_t instance) {
	if (!orgPowerGateVcn)
		return 1;
	auto result = reinterpret_cast<uint32_t (*)(uint64_t, uint32_t, uint32_t)>(orgPowerGateVcn)(self, gate, instance);
	LOG("vcnpath: native power gate %u instance %u returned PP_Result %u", gate, instance, result);
	return result;
}

uint64_t legacyPowerGateVcn(uint64_t self, uint64_t gateIt, uint64_t instIt, uint64_t, uint64_t, uint64_t) {
	uint32_t gate = gateIt & 0xFFFFFFFF, instance = instIt & 0xFFFFFFFF;
	// PSM_ReArbit gates VCN1 separately. Its request must not power down Rembrandt's VCN0.
	if (gate > 1 || instance != 0)
		return nativePowerGateVcn(self, gate, instance);
	if (!gMailboxLock)
		return 2;
	IOLockLock(gMailboxLock);
	// 25G332 gates twice during initialization, before VCN is used. The earlier shim sent
	// PowerDownVcn here and wedged the mailbox. Keep Apple's path until we have powered VCN up.
	if (gate && !gVcnUp) {
		IOLockUnlock(gMailboxLock);
		return nativePowerGateVcn(self, gate, instance);
	}
	if ((!gate && gVcnUp) || !gVcnDpmEnabled) {
		auto result = gVcnDpmEnabled ? 1u : 2u;
		IOLockUnlock(gMailboxLock);
		LOG("vcnpath: power gate %u instance %u, current powered %u, DPM enabled %u, PP_Result %u", gate, instance,
		    gVcnUp, gVcnDpmEnabled, result);
		return result;
	}
	uint32_t arg = 0;
	auto response = sendMsgUnlocked(gate ? PPSMC_MSG_PowerDownVcn : PPSMC_MSG_PowerUpVcn, arg, 1000);
	if (response == 1)
		gVcnUp = !gate;
	IOLockUnlock(gMailboxLock);
	LOG("vcnpath: power %s instance %u, SMU response %u", gate ? "down" : "up", instance, response);
	return response == 1 ? 1 : 2;
}

// --- HWLibs hooks -----------------------------------------------------------------------------------------

// Phw_SwSmu_PowerGateVcn(hwmgr, gate, instance) / PowerGateJpeg(hwmgr, gate) -> PP result (1 = OK).
// HWLibs PSM_ReArbit ungates/gates VCN instance 0 by its active flag and, when PHM_IsVcn1Supported
// (Navi 2x table), instance 1 by its own flag: right before the first VCN start it sends ungate(0)
// then gate(1). Rembrandt has one VCN instance (Linux yellow_carp_dpm_set_vcn_enable takes none), so
// instance 1 is a no-op here; acting on it powered the only VCN down. PowerGateJpeg has no instance.
uint64_t gateVcnJpeg(bool vcn, uint64_t hwmgr, uint64_t gateIt, uint64_t inst, uint64_t d, uint64_t e, uint64_t f) {
	if (safeBoot()) {
		if (vcn)
			return legacyPowerGateVcn(hwmgr, gateIt, inst, d, e, f);
		auto org = orgPowerGateJpeg;
		return org ? reinterpret_cast<Fn6>(org)(hwmgr, gateIt, inst, d, e, f) : 1;
	}
	uint8_t mode = vcnBootMode();
	mach_vm_address_t org = vcn ? orgPowerGateVcn : orgPowerGateJpeg;
	if (mode == VcnOff)
		return org ? reinterpret_cast<Fn6>(org)(hwmgr, gateIt, inst, d, e, f) : 1;
	vcnNoteGateCall();
	bool up = !(gateIt & 0xFFFFFFFF);
	if (vcn && (inst & 0xFFFFFFFF)) {
		static uint32_t logged;
		if (logged++ < 32)
			LOG("vcn: PowerPlay %s VCN instance %u: Rembrandt has one instance, ignored", up ? "ungate" : "gate",
			    static_cast<uint32_t>(inst));
		return 1;
	}
	return setVcnPower(vcn, up, vcn ? "PowerPlay, instance 0" : "PowerPlay") ? 1 : 2;
}

uint64_t wrapGateVcn(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
	return gateVcnJpeg(true, a, b, c, d, e, f);
}

uint64_t wrapGateJpeg(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
	return gateVcnJpeg(false, a, b, c, d, e, f);
}

// Linux (APU): smu_hw_init powers VCN and JPEG up before any VCN/JPEG register access. Here: before
// HWLibs' VCN hw init (Apple's later PowerGateVcn/Jpeg calls then gate/ungate them).
uint64_t wrapVcnHwInit(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
	bool on = !safeBoot() && vcnBootMode() != VcnOff;
	if (on) {
		setVcnPower(true, true, "VCN hw init");
		setVcnPower(false, true, "VCN hw init");
		vcnNoteHwInit();
		diskLogSync(300);
	}
	auto r = orgVcnHwInit ? reinterpret_cast<Fn6>(orgVcnHwInit)(a, b, c, d, e, f) : 0;
	if (on)
		LOG("vcn: vcn_hw_init -> %#llx (mode %s, VCN %s)", r & 0xFFFFFFFF, vcnModeName(vcnBootMode()),
		    gVcnUp ? "powered" : "gated");
	return r;
}

// vcn_start_queue(vcn, queue) -> 0 = OK. Linux vcn_v3_0_start begins with PowerUpVcn.
uint64_t wrapVcnStartQueue(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
	static uint32_t logged;
	bool on = !safeBoot() && vcnBootMode() != VcnOff;
	uint32_t starts = 0;
	if (on) {
		if (!gVcnUp)
			setVcnPower(true, true, "VCN start");
		if (!gJpegUp)
			setVcnPower(false, true, "VCN start");
		if (logged < 8)
			diskLogSync(300);  // the first starts are the risky ones: their log lines on disk first
		starts = vcnNoteStart();
	}
	auto r = orgVcnStartQueue ? reinterpret_cast<Fn6>(orgVcnStartQueue)(a, b, c, d, e, f) : 0;
	if (on && logged < 32) {
		logged++;
		LOG("vcn: vcn_start_queue #%u -> %#llx (VCN %s)", starts, r & 0xFFFFFFFF, gVcnUp ? "powered" : "gated");
	}
	return r;
}

void inspectVcnFeature() {
	uint32_t features = 0;
	auto response = sendMsg(PPSMC_MSG_GetEnabledSmuFeatures, features);
	gVcnDpmEnabled = response == 1 && (features & (1u << 11));
	LOG("vcnpath: GetEnabledSmuFeatures response %u, low mask %#x, VCN DPM bit11 %u",
	    response, features, gVcnDpmEnabled);
}

uint8_t gContext[0x100];  // opaque handle handed back to TTL

const char *const opNames[] {
	"event_notify", "full_asic_reset", "per_engine_reset", "pp_table_control", "overdrive_control",
	"fan_control", "thermal_control", "fullscreen_event", "dpm_control", "power_control",
	"ips_control", "azalia_control", "ulv_control", "gfx_off_control", "system_features_control",
	"i2c_control", "power_feature_caps", "pm_log", "query_ras_status", "notify_number_of_displays",
	"push_to_stb",
};
constexpr size_t OpCount = arrsize(opNames);

// Op argument shapes vary (some take an enum/int, not a struct pointer), so log raw values only.
template <size_t I>
uint64_t opStub(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t, uint64_t) {
	LOG("smu op %s(%llx, %llx, %llx, %llx)", opNames[I], a, b, c, d);
	return 0;
}

#define OPS4(n) opStub<n>, opStub<n + 1>, opStub<n + 2>, opStub<n + 3>
const Fn6 ops[] {OPS4(0), OPS4(4), OPS4(8), OPS4(12), OPS4(16), opStub<20>};
static_assert(arrsize(ops) == OpCount, "one stub per op");

uint64_t smuSwInit(uint64_t in, uint64_t out, uint64_t, uint64_t, uint64_t, uint64_t) {
	if (!gMailboxLock) {
		gMailboxLock = IOLockAlloc();
		if (!gMailboxLock) {
			LOG("smu_sw_init: no mailbox lock");
			return 1;
		}
	}
	auto i = reinterpret_cast<uint32_t *>(in);
	auto o = reinterpret_cast<uint8_t *>(out);
	if (!i || !o || i[0] != 0x2c0 || *reinterpret_cast<uint32_t *>(o) != 0x50) {
		LOG("smu_sw_init: unexpected structs");
		return 1;
	}
	*reinterpret_cast<void **>(o + 0x8) = gContext;

	uint32_t arg = 0;
	auto resp = sendMsg(PPSMC_MSG_GetSmuVersion, arg);
	LOG("smu_sw_init: PMFW version %u.%u.%u (resp %u)", (arg >> 16) & 0xFF, (arg >> 8) & 0xFF, arg & 0xFF, resp);

	// The APU keeps GC/SDMA/CP state across VM runs (and from the host driver): active HQDs, a wedged
	// KIQ, latched errors. Reset the GFX engines the way Linux does on Rembrandt (yellow_carp_mode2_reset)
	// before PSP/RLC bring-up reloads their firmware. PSP and PMFW keep running.
	constexpr uint32_t GrbmStatus = 0x1260 + 0x0da4, MecIp = 0x1260 + 0x0f48;
	LOG("smu_sw_init: before MODE2 reset: GRBM_STATUS %x MEC1 IP %x", mmioRead(GrbmStatus), mmioRead(MecIp));
	// A previous VM run leaves the CP/SDMA running (restart1: GRBM a0003028, MEC1 IP 453); PMFW then
	// never finishes MODE2 and the PSP ignores every ring command afterwards. Halt them first.
	if (!checkKernelArgument("-rmbnohalt"))
		haltGfxEngines("before MODE2");
	if (checkKernelArgument("-rmbnomode2")) {  // experiment: rely on the previous run's exit MODE2
		LOG("smu_sw_init: MODE2 skipped (-rmbnomode2)");
		return 0;
	}
	arg = 2;  // SMU_RESET_MODE_2
	resp = sendMsg(PPSMC_MSG_GfxDeviceDriverReset, arg, 5000);
	IOSleep(100);
	LOG("smu_sw_init: MODE2 reset resp %u; GRBM_STATUS %x MEC1 IP %x", resp, mmioRead(GrbmStatus), mmioRead(MecIp));
	return 0;
}

uint64_t smuHwInit(uint64_t handle, uint64_t in, uint64_t out, uint64_t, uint64_t, uint64_t) {
	if (!handle || !in || !out)
		return 1;
	// Keep GFX powered while the PSP/RLC/GC bring-up below us pokes its registers.
	uint32_t arg = 0;
	LOG("smu_hw_init: DisallowGfxOff resp %u", sendMsg(PPSMC_MSG_DisallowGfxOff, arg));
	if (vcnPrepOn())
		inspectVcnFeature();
	applyGcGolden();
	startGoldenGuard();
	dmubPollerStart();

	auto table = reinterpret_cast<Fn6 *>(out + 0x8);  // smu_hw_init fills out+0x8..0xa8
	for (size_t i = 0; i < OpCount; i++)
		table[i] = ops[i];
	__atomic_store_n(&gSmuHwReady, true, __ATOMIC_RELEASE);
	return 0;
}

uint64_t smuHwExit(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
	LOG("smu_hw_exit");
	return 0;
}

uint64_t smuSwExit(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
	LOG("smu_sw_exit");
	return 0;
}

}  // namespace

bool smuVcnPowered() { return gVcnUp; }
bool smuJpegPowered() { return gJpegUp; }

// Stop the command processors and SDMA the way Linux gfx/sdma hw_fini do (cp_enable/sdma_enable
// false), then wait for the GUI to go idle.
void haltGfxEngines(const char *why) {
	constexpr uint32_t GC0 = 0x1260;
	constexpr uint32_t GrbmStatus = GC0 + 0x0da4, MecCntl = GC0 + 0x0f55, MeCntl = GC0 + 0x0f56,
	                   Sdma0F32Cntl = GC0 + 0x002a;
	auto before = mmioRead(GrbmStatus);
	mmioWrite(MecCntl, (1u << 30) | (1u << 28));                              // MEC_ME1/ME2_HALT
	mmioWrite(MeCntl, mmioRead(MeCntl) | (1u << 28) | (1u << 26) | (1u << 24));  // ME/PFP/CE_HALT
	mmioWrite(Sdma0F32Cntl, mmioRead(Sdma0F32Cntl) | 1);                         // HALT
	int ms = 0;
	while ((mmioRead(GrbmStatus) & (1u << 31)) && ms < 200) {
		IODelay(1000);
		ms++;
	}
	LOG("halt %s: GRBM_STATUS %x -> %x after %d ms, MEC_CNTL %x ME_CNTL %x SDMA0_F32_CNTL %x", why, before,
	    mmioRead(GrbmStatus), ms, mmioRead(MecCntl), mmioRead(MeCntl), mmioRead(Sdma0F32Cntl));
}

// Linux resets the APU's GFX (yellow_carp_mode2_reset) only after psp_suspend; doing it at the next
// VM start instead finds the CP running again (QEMU's device reset clears our halt) and PMFW never
// answers (restart2). Called at guest shutdown after the PSP teardown (-rmbnoexitreset: don't).
void smuExitReset(const char *tag) {
	if (checkKernelArgument("-rmbnoexitreset"))
		return;
	uint32_t arg = 2;  // SMU_RESET_MODE_2
	auto resp = sendMsg(PPSMC_MSG_GfxDeviceDriverReset, arg, 5000);
	IOSleep(100);
	LOG("%s: MODE2 reset resp %u; GRBM_STATUS %x MEC1 IP %x, SMU resp now %x", tag, resp,
	    mmioRead(0x1260 + 0x0da4), mmioRead(0x1260 + 0x0f48), mmioRead(RegResp));
}

void smuRoute(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (vcnPrepOn()) {
		KernelPatcher::RouteRequest vcn[] {
			{"_Phw_SwSmu_PowerGateVcn", wrapGateVcn, orgPowerGateVcn},
			{"_Phw_SwSmu_PowerGateJpeg", wrapGateJpeg, orgPowerGateJpeg},
			{"_vcn_hw_init", wrapVcnHwInit, orgVcnHwInit},
			{"_vcn_start_queue", wrapVcnStartQueue, orgVcnStartQueue},
		};
		bool ok = patcher.routeMultiple(index, vcn, arrsize(vcn), address, size);
		LOG("vcnprep: SMU/VCN hooks %s (gate VCN %d JPEG %d, hw_init %d, start_queue %d)", ok ? "installed" : "FAILED",
		    orgPowerGateVcn != 0, orgPowerGateJpeg != 0, orgVcnHwInit != 0, orgVcnStartQueue != 0);
		patcher.clearError();
	}
	KernelPatcher::RouteRequest requests[] {
		{"_smu_sw_init", smuSwInit},
		{"_smu_hw_init", smuHwInit},
		{"_smu_hw_exit", smuHwExit},
		{"_smu_sw_exit", smuSwExit},
	};
	if (!patcher.routeMultiple(index, requests, address, size))
		LOG("smu: failed to route SWIP entry points (err %d)", patcher.getError());
	else
		LOG("smu: SWIP entry points replaced");
	patcher.clearError();
}
