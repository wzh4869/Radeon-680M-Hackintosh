#pragma once
#include <stdint.h>

// Changes the IOAccelerator system-memory budget for this 16 GiB configuration only.
constexpr uint64_t redmiSharedBudget(uint32_t pciVendorDevice, uint64_t ramBytes, uint64_t nativeBytes) {
	constexpr uint64_t gib = 1ULL << 30;
	if (pciVendorDevice == 0x16811002 && ramBytes == 16 * gib && nativeBytes == 6 * gib)
		return ramBytes / 2;
	return nativeBytes;
}
