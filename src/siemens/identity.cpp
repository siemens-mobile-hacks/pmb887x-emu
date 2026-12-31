#include "identity.h"

#include "siemens/recalc.h"
#include "utils/file.h"

#include <spdlog/spdlog.h>

#include <stdexcept>
#include <utility>

namespace SiemensFW {

static const uint32_t RECALCULATED_SKEY = 12345678;

Identity prepareIdentity(const std::string &path, IdentityMode mode, const std::string &esn, const std::string &imei) {
	if (mode == IdentityMode::RECOVER && !path.empty()) {
		try {
			if (auto otp = recoverOtp(path))
				return { *otp, std::nullopt };
		} catch (const std::exception &error) {
			spdlog::warn("{}", error.what());
		}
	}

	std::vector<uint8_t> fullflash;
	if (!path.empty() && !readFile(path, fullflash))
		throw std::runtime_error("Can't read fullflash: " + path);

	Identity identity;
	identity.otp = buildOtp(fullflash, esn, imei);
	if (mode != IdentityMode::RECALCULATE)
		return identity;

	Keys keys;
	keys.imei = imei;
	keys.esn = (uint32_t) std::stoul(esn, nullptr, 16);
	keys.skey = RECALCULATED_SKEY;
	keys.masterKeys.fill(RECALCULATED_SKEY);
	auto result = recalculateFullflash(fullflash, keys);
	if (result && result->changed)
		identity.patchedFullflash = std::move(fullflash);
	return identity;
}

}
