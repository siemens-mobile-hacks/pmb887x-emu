#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace SiemensFW {

static const uint16_t AMD_FLASH_VID = 0x0001;

struct FlashId {
	uint16_t vid = 0;
	std::array<uint16_t, 3> pid = {};
};

std::string esnToOtp(const std::string &esn);
std::string imeiToOtp(const std::string &imei);
std::string buildEgoldOtp(const FlashId &flashId, const std::string &esn, const std::string &imei);

}
