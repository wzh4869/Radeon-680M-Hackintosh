//
//  sentinel.cpp: NVRAM boot sentinel `rmbgfx-safe`, ported from Radeonized (rbgpu-safe).
//
//  The risky changes of a reliability build (VCN hooks, VRAM trim) can hang a boot before the log
//  reaches the disk. The latch makes the NEXT boot fall back to the last known-good behavior
//  (candidate 25: no VCN hooks, no VRAM trim, old video-property hiding) exactly once:
//    - boot starts, latch absent or "0": write "1" + IONVRAM-FORCESYNCNOW-PROPERTY (the only
//      sequence that reaches IODTNVRAM::syncInternal), clear it again after 60 s uptime;
//    - boot starts, latch still set: the previous boot died in its first 60 s. Clear the latch
//      FIRST (the rescue must never outlive the boot that consumes it), then safeBoot() = true.
//  "0" is the durable disarmed state (absent = never armed = normal boot).
//  -rmbnosentinel: off for the session. /options unreachable: unprotected, logged.
//

#include "rmb.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>

namespace {

constexpr const char *Key = "rmbgfx-safe";
constexpr uint64_t SentinelMs = 60000;
volatile uint32_t gDecided;
volatile bool gSafe;
IORegistryEntry *gOptions;

void store(bool safe) {
	gSafe = safe;
	__atomic_store_n(&gDecided, 1u, __ATOMIC_RELEASE);
}

// /options is retained by fromPath and kept for the boot (same as Radeonized).
IORegistryEntry *options() {
	if (!gOptions)
		gOptions = IORegistryEntry::fromPath("/options", gIODTPlane);
	return gOptions;
}

// "0" (OSData from `nvram key=0`, or OSString from setProperty) = disarmed; absent = never armed;
// anything else = the previous boot armed the latch and did not reach the clear.
bool latched(IORegistryEntry *opts) {
	OSObject *val = opts->getProperty(Key);
	if (!val)
		return false;
	if (auto data = OSDynamicCast(OSData, val))
		return !(data->getLength() >= 1 && *static_cast<const char *>(data->getBytesNoCopy()) == '0');
	if (auto str = OSDynamicCast(OSString, val))
		return !str->isEqualTo("0");
	return true;
}

// setProperty + IONVRAM-FORCESYNCNOW-PROPERTY reaches IODTNVRAM::syncInternal; removeProperty alone
// only edits the in-memory copy. Returns whether the value reads back.
bool writeLatch(IORegistryEntry *opts, const char *value) {
	if (auto v = OSString::withCString(value)) {
		opts->setProperty(Key, v);
		v->release();
	}
	if (auto sync = OSString::withCString("now")) {
		opts->setProperty("IONVRAM-FORCESYNCNOW-PROPERTY", sync);
		sync->release();
	}
	OSObject *v = opts->getProperty(Key);
	if (auto data = OSDynamicCast(OSData, v))
		return data->getLength() >= 1 && *static_cast<const char *>(data->getBytesNoCopy()) == value[0];
	if (auto str = OSDynamicCast(OSString, v))
		return str->isEqualTo(value);
	return false;
}

// Decides this boot and publishes safeBoot(). Returns true when the latch is armed and the caller
// must start the clear thread.
bool decide(IORegistryEntry *opts) {
	if (!opts) {
		LOG("sentinel: /options unreachable in the device tree: this boot is unprotected (no safe-boot fallback)");
		store(false);
		return false;
	}
	if (latched(opts)) {
		// Clear before anything else: the rescue must never outlive the boot that consumes it.
		bool cleared = writeLatch(opts, "0");
		store(true);
		LOG("sentinel: %s was still set: the previous boot did not survive its first %llu s. Coming up in SAFE "
		    "mode this boot (candidate 25 behavior: no VCN hooks, no VRAM trim, old video hiding); latch %s", Key,
		    static_cast<unsigned long long>(SentinelMs / 1000),
		    cleared ? "cleared, next boot armed again" : "clear FAILED, check NVRAM");
		return false;
	}
	store(false);
	if (!writeLatch(opts, "1")) {
		// An armed latch with no clear path would turn every following boot into a safe boot.
		writeLatch(opts, "0");
		LOG("sentinel: arming %s failed (read-back mismatch): latch removed, this boot runs unprotected", Key);
		return false;
	}
	LOG("sentinel: armed %s for %llu s", Key, static_cast<unsigned long long>(SentinelMs / 1000));
	return true;
}

void clearThread(void *, wait_result_t) {
	IOSleep(SentinelMs);
	auto opts = gOptions ? gOptions : options();
	bool ok = opts && writeLatch(opts, "0");
	LOG("sentinel: boot survived %llu s: latch %s", static_cast<unsigned long long>(SentinelMs / 1000),
	    ok ? "cleared" : "CLEAR FAILED (next boot will be a safe boot)");
}

bool startClear() {
	thread_t t;
	if (kernel_thread_start(clearThread, nullptr, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
		return true;
	}
	if (auto opts = options())
		writeLatch(opts, "0");
	LOG("sentinel: clear thread start FAILED: latch removed again, this boot runs unprotected");
	return false;
}

void waitOptions(void *, wait_result_t) {
	IORegistryEntry *opts = nullptr;
	for (int i = 0; i < 150 && !(opts = options()); i++)
		IOSleep(100);
	if (decide(opts))
		startClear();
}

}  // namespace

void sentinelStart() {
	if (checkKernelArgument("-rmbnosentinel")) {
		LOG("sentinel: disabled (-rmbnosentinel)");
		store(false);
		return;
	}
	if (auto opts = options()) {
		if (decide(opts))
			startClear();
		return;
	}
	thread_t t;
	if (kernel_thread_start(waitOptions, nullptr, &t) == KERN_SUCCESS)
		thread_deallocate(t);
	else
		decide(nullptr);
}

bool safeBoot() {
	for (int i = 0; i < 500 && !__atomic_load_n(&gDecided, __ATOMIC_ACQUIRE); i++)
		IOSleep(10);
	if (!__atomic_load_n(&gDecided, __ATOMIC_ACQUIRE)) {
		static bool logged;
		if (!logged) {
			logged = true;
			LOG("sentinel: no decision after 5 s: unprotected boot");
		}
		return false;
	}
	return gSafe;
}
