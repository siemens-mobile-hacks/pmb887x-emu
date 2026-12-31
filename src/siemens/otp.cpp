#include "otp.h"

#include "utils/binary.h"
#include "utils/string.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdint>
#include <stdexcept>

namespace SiemensFW {

std::string imeiToOtp(const std::string &imei) {
	if (imei.length() != 15)
		throw std::invalid_argument("Invalid IMEI: " + imei);
	if (!std::all_of(imei.begin(), imei.end(), [](char digit) { return digit >= '0' && digit <= '9'; }))
		throw std::invalid_argument("Invalid IMEI: " + imei);

	std::string otpImei;
	for (size_t index = 0; index < imei.length() - 1; index += 2) {
		otpImei += imei[index + 1];
		otpImei += imei[index];
	}

	return otpImei + "FF";
}

static void validateEsn(const std::string &esn) {
	if (esn.length() != 8)
		throw std::invalid_argument("Invalid ESN: " + esn);
	if (!std::all_of(esn.begin(), esn.end(), [](uint8_t digit) { return std::isxdigit(digit); }))
		throw std::invalid_argument("Invalid ESN: " + esn);
}

std::string esnToOtp(const std::string &esn) {
	validateEsn(esn);

	static const uint8_t ESN_KEY[] = { 0x32, 0xE5, 0xF7, 0x03 };
	static const char HEX_DIGITS[] = "0123456789ABCDEF";
	std::string otpEsn;

	for (size_t index = 0; index < 4; index++) {
		auto byteString = esn.substr((3 - index) * 2, 2);
		uint8_t value = std::stoul(byteString, nullptr, 16);
		uint8_t result = (value ^ ESN_KEY[index]);

		otpEsn += HEX_DIGITS[(result >> 4)];
		otpEsn += HEX_DIGITS[(result & 0x0F)];
	}

	return otpEsn + "00000000";
}

/*
 * EGOLD firmware mixes the flash ID with the first four words of the flash OTP:
 *   ESN[15:0]  = ror(ror(vid ^ OTP0, 5) ^ OTP2, 3)
 *   ESN[31:16] = rol(rol(pid ^ OTP1, 4) ^ OTP3, 2)
 * OTP0 and OTP1 are zero here. The IMEI starts at OTP4 on Intel and ST flash and at OTP8 on AMD flash.
 */
std::string buildEgoldOtp(const FlashId &flashId, const std::string &esn, const std::string &imei) {
	validateEsn(esn);
	uint32_t value = (uint32_t) std::stoul(esn, nullptr, 16);
	uint16_t low = (uint16_t) value;
	uint16_t high = (uint16_t) (value >> 16);

	std::array<uint8_t, 8> serial = {};
	writeUInt16LE(&serial[4], std::rotr(flashId.vid, 5) ^ std::rotl(low, 3));
	writeUInt16LE(&serial[6], std::rotl(flashId.pid[0], 4) ^ std::rotr(high, 2));

	std::string padding = flashId.vid == AMD_FLASH_VID ? "FFFFFFFFFFFFFFFF" : "";
	return bytesToHex(serial.data(), serial.size()) + padding + imeiToOtp(imei);
}

}
