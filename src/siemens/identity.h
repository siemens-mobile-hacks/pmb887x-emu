#pragma once

#include "siemens/fullflash.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace SiemensFW {

enum class IdentityMode {
	GIVEN,
	RECOVER,
	RECALCULATE,
};

struct Identity {
	Otp otp;
	std::optional<std::vector<uint8_t>> patchedFullflash;
};

// The given ESN and IMEI are also the fallback when they can't be recovered from the fullflash.
Identity prepareIdentity(const std::string &path, IdentityMode mode, const std::string &esn, const std::string &imei);

}
