#pragma once

#include "siemens/otp.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace SiemensFW {

class Eeprom;

enum class ChipFamily {
	SGOLD,
	EGOLD,
};

struct BootcoreVersion {
	uint8_t major = 0;
	uint8_t minor = 0;
};

struct BootcoreLayout {
	ChipFamily chipFamily = ChipFamily::SGOLD;
	BootcoreVersion version;
	size_t hashOffset = 0;
	std::optional<size_t> imeiOffset = std::nullopt;
	std::optional<FlashId> flashId = std::nullopt;
};

struct FullflashInfo {
	std::string device;
	std::string vendor;
	std::string model;
	BootcoreVersion bootcoreVersion;
	std::string imei;
	std::vector<uint8_t> bkey;
	std::vector<uint8_t> skey;
	std::vector<uint8_t> hash;
	std::vector<uint8_t> securityBlocksMd5;
};

struct Otp {
	std::string otp0;
	std::string otp1;
};

Otp buildOtp(const std::vector<uint8_t> &fullflash, const std::string &esn, const std::string &imei);
std::string probeFlashId(const std::string &path);
std::optional<FullflashInfo> probeFullflash(const std::string &path);
std::optional<BootcoreLayout> getBootcoreLayout(const std::vector<uint8_t> &fullflash);
std::optional<FullflashInfo> getFullflashInfo(const Eeprom &eeprom, const std::vector<uint8_t> &fullflash);
std::optional<Otp> recoverOtp(const std::string &path);

}
