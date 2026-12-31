#include "fullflash.h"

#include "crypto/md5.h"
#include "siemens/bruteforce.h"
#include "siemens/crypto.h"
#include "siemens/eeprom.h"
#include "siemens/esn.h"
#include "utils/binary.h"
#include "utils/file.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <format>
#include <fstream>
#include <map>
#include <stdexcept>

namespace SiemensFW {

static const size_t BOOTCORE_MAGIC_OFFSET = 0x3C;
static const size_t INTERFACE_OFFSETS[] = { 0x200, 0x1200 };
static const size_t MODEL_OFFSET = 0x8FC70;
static const size_t VENDOR_OFFSET = 0x8FC80;
static const size_t VENDOR_OFFSETS[] = { VENDOR_OFFSET, 0x220, 0x880, 0xC80 };
static const size_t EGOLD_BOOTCORE_STEP = 0x200000;
static const size_t EGOLD_BOOTCORE_MIN_SIZE = 0x340;
static const size_t EGOLD_BOOTCORE_INFO_OFFSET = 0x200;
static const size_t EGOLD_INTERFACE_OFFSET = 0x204;
static const size_t EGOLD_MODEL_OFFSET = 0x30C;
static const size_t EGOLD_A50_HASH_OFFSET = 0x32E;
static const size_t EGOLD_HASH_OFFSET = 0x330;
static const size_t EGOLD_FLASH_ID_OFFSET = 0x7FE26;
static const size_t EGOLD_FIRMWARE_MODEL_OFFSET = 0x7FF70;
static const uint16_t AMD_EXTENDED_PID = 0x227E;
static const std::map<uint16_t, uint16_t> AMD_THIRD_PIDS = {
	{ 0x220C, 0x2201 },
	{ 0x2212, 0x2200 },
	{ 0x221D, 0x2200 },
	{ 0x2221, 0x2201 },
	{ 0x2222, 0x2201 },
};
static const uint32_t BOOTCORE_MAGIC = 0x544B4A43;
static const uint16_t INTERFACE_MAGIC = 0x534C;

struct SerialNumbers {
	std::string esn;
	std::string imei;
};

static std::string buildDeviceName(const std::string &model) {
	auto device = "siemens-" + model;
	std::transform(device.begin(), device.end(), device.begin(), [](uint8_t value) { return std::tolower(value); });
	return device;
}

static bool readString(std::ifstream &input, size_t offset, size_t length, std::string &value) {
	std::vector<char> data(length);
	input.clear();
	input.seekg((std::streamoff) offset);
	if (!input.read(data.data(), (std::streamsize) data.size()))
		return false;

	auto end = std::find(data.begin(), data.end(), 0);
	if (end == data.end())
		return false;
	if (!std::all_of(end, data.end(), [](char character) { return character == 0; }))
		return false;

	value.assign(data.begin(), end);
	return !value.empty();
}

static bool isSiemensVendor(const std::string &vendor) {
	return vendor == "SIEMENS" || vendor == "BENQ-SIEMENS";
}

static bool readString(const std::vector<uint8_t> &data, size_t offset, size_t length, std::string &value) {
	if (offset > data.size())
		return false;
	if (length > data.size() - offset)
		return false;

	value.clear();
	for (size_t index = 0; index < length; index++) {
		uint8_t character = data[offset + index];
		if (character == 0)
			return true;
		value.push_back((char) character);
	}

	return false;
}

static std::optional<FullflashInfo> readModel(const std::vector<uint8_t> &fullflash, size_t offset) {
	FullflashInfo info;
	if (!readString(fullflash, offset + 16, 16, info.vendor))
		return std::nullopt;
	if (!isSiemensVendor(info.vendor))
		return std::nullopt;
	if (!readString(fullflash, offset, 16, info.model))
		return std::nullopt;
	if (info.model.empty())
		return std::nullopt;

	info.device = buildDeviceName(info.model);
	return info;
}

static std::optional<size_t> findEgoldBootcore(const std::vector<uint8_t> &fullflash) {
	static const size_t INFO_SIZE = EGOLD_BOOTCORE_MIN_SIZE - EGOLD_BOOTCORE_INFO_OFFSET;

	for (size_t bootcore = 0; bootcore + EGOLD_BOOTCORE_MIN_SIZE <= fullflash.size(); bootcore += EGOLD_BOOTCORE_STEP) {
		if (readUInt16LE(&fullflash[bootcore + EGOLD_INTERFACE_OFFSET + 2]) == INTERFACE_MAGIC)
			return bootcore;

		bool isErased = isErasedData(&fullflash[bootcore + EGOLD_BOOTCORE_INFO_OFFSET], INFO_SIZE);
		if (isErased && readModel(fullflash, bootcore + EGOLD_FIRMWARE_MODEL_OFFSET))
			return bootcore;
	}
	return std::nullopt;
}

static std::optional<FlashId> readEgoldFlashId(const std::vector<uint8_t> &fullflash, size_t bootcore) {
	size_t offset = bootcore + EGOLD_FLASH_ID_OFFSET;
	if (offset + 4 > fullflash.size())
		return std::nullopt;
	if (isErasedData(&fullflash[offset], 4))
		return std::nullopt;

	uint16_t vid = readUInt16LE(&fullflash[offset]);
	uint16_t pid = readUInt16LE(&fullflash[offset + 2]);
	if (vid != AMD_FLASH_VID)
		return FlashId { vid, { pid } };

	auto thirdPid = AMD_THIRD_PIDS.find(pid);
	if (thirdPid == AMD_THIRD_PIDS.end())
		return FlashId { vid, { AMD_EXTENDED_PID, pid } };
	return FlashId { vid, { AMD_EXTENDED_PID, pid, thirdPid->second } };
}

static std::optional<BootcoreLayout> getEgoldBootcoreLayout(const std::vector<uint8_t> &fullflash) {
	auto bootcore = findEgoldBootcore(fullflash);
	if (!bootcore)
		return std::nullopt;

	std::string model;
	bool isA50 = readString(fullflash, *bootcore + EGOLD_MODEL_OFFSET, 16, model) && model == "A50";
	const uint8_t *version = &fullflash[*bootcore + EGOLD_INTERFACE_OFFSET];

	BootcoreLayout layout;
	layout.chipFamily = ChipFamily::EGOLD;
	layout.version = { version[1], version[0] };
	layout.hashOffset = *bootcore + (isA50 ? EGOLD_A50_HASH_OFFSET : EGOLD_HASH_OFFSET);
	layout.flashId = readEgoldFlashId(fullflash, *bootcore);
	return layout;
}

static std::optional<FullflashInfo> readEgoldModel(const std::vector<uint8_t> &fullflash) {
	auto bootcore = findEgoldBootcore(fullflash);
	if (!bootcore)
		return std::nullopt;
	if (auto info = readModel(fullflash, *bootcore + EGOLD_FIRMWARE_MODEL_OFFSET))
		return info;
	return readModel(fullflash, *bootcore + EGOLD_MODEL_OFFSET);
}

std::optional<FullflashInfo> probeFullflash(const std::string &path) {
	std::ifstream input(path, std::ios::binary);
	if (!input)
		return std::nullopt;

	for (size_t offset : VENDOR_OFFSETS) {
		FullflashInfo info;
		if (!readString(input, offset, 16, info.vendor))
			continue;
		if (!isSiemensVendor(info.vendor))
			continue;
		if (!readString(input, offset - 16, 16, info.model))
			continue;

		info.device = buildDeviceName(info.model);
		return info;
	}

	std::vector<uint8_t> fullflash;
	if (!readFile(path, fullflash))
		return std::nullopt;
	return readEgoldModel(fullflash);
}

std::string probeFlashId(const std::string &path) {
	std::vector<uint8_t> fullflash;
	if (!readFile(path, fullflash))
		return "";

	auto bootcore = getBootcoreLayout(fullflash);
	if (!bootcore || !bootcore->flashId)
		return "";
	const auto &[vid, pid] = *bootcore->flashId;
	return std::format("{:04X}:{:04X}:{:04X}:{:04X}", vid, pid[0], pid[1], pid[2]);
}

static std::optional<BootcoreVersion> readBootcoreVersion(const std::vector<uint8_t> &fullflash) {
	for (size_t offset : INTERFACE_OFFSETS) {
		if (fullflash.size() < offset + 4)
			continue;
		if (readUInt16LE(&fullflash[offset + 2]) != INTERFACE_MAGIC)
			continue;

		return BootcoreVersion { fullflash[offset + 1], fullflash[offset] };
	}
	return std::nullopt;
}

std::optional<BootcoreLayout> getBootcoreLayout(const std::vector<uint8_t> &fullflash) {
	if (fullflash.size() < BOOTCORE_MAGIC_OFFSET + 4)
		return std::nullopt;
	if (readUInt32LE(&fullflash[BOOTCORE_MAGIC_OFFSET]) != BOOTCORE_MAGIC)
		return getEgoldBootcoreLayout(fullflash);

	auto version = readBootcoreVersion(fullflash);
	if (!version)
		return std::nullopt;

	uint16_t versionNumber = ((uint16_t) version->major << 8) | version->minor;
	BootcoreLayout layout;
	switch (versionNumber) {
		case 0x0200:
			layout = { ChipFamily::SGOLD, *version, 0x238, 0x65C };
			break;
		case 0x0202:
			layout = { ChipFamily::SGOLD, *version, 0x23C, 0x660 };
			break;
		case 0x0300:
			layout = { ChipFamily::SGOLD, *version, 0x3E400, 0x3E410 };
			break;
		default:
			return std::nullopt;
	}

	size_t requiredSize = std::max(layout.hashOffset + 16, *layout.imeiOffset + 15);
	if (fullflash.size() < requiredSize)
		return std::nullopt;
	return layout;
}

static bool decodeImeiBlock(std::vector<uint8_t> data, bool fullBlock, std::string &imei) {
	if (data.size() != 10)
		return false;

	imeiCipherDecrypt(data.data(), fullBlock);

	uint8_t xorEven = 0;
	uint8_t xorOdd = 0;
	for (size_t index = 0; index < 8; index++) {
		if ((index & 1) != 0) {
			xorOdd ^= data[index];
		} else {
			xorEven ^= data[index];
		}
	}
	if (data[8] != (fullBlock ? xorOdd : xorEven))
		return false;
	if (data[9] != (uint8_t) (xorOdd ^ xorEven ^ 0xFF))
		return false;

	std::string value;
	value.reserve(15);
	for (size_t index = 0; index < 7; index++) {
		uint8_t low = (data[index] & 0xF);
		uint8_t high = (data[index] >> 4);
		if (low > 9)
			return false;
		if (high > 9)
			return false;
		value += (char) ('0' + low);
		value += (char) ('0' + high);
	}
	uint8_t checkDigit = (data[7] >> 4);
	if ((data[7] & 0xF) != 0)
		return false;
	if (calculateImeiCheckDigit(value) != checkDigit)
		return false;
	value += (char) ('0' + checkDigit);

	imei = value;
	return true;
}

static std::vector<std::vector<uint8_t>> readBkeyCandidates(const Eeprom &eeprom) {
	static const std::array<uint8_t, 16> CLEARED_BKEY = {};

	std::vector<std::vector<uint8_t>> candidates;
	if (auto bkey = eeprom.readBkeyArea()) {
		if (*bkey != CLEARED_BKEY)
			candidates.emplace_back(bkey->begin(), bkey->end());
		return candidates;
	}

	for (uint32_t id : { 52, 320 }) {
		if (eeprom.hasBlock(id))
			candidates.push_back(eeprom.readBlock(id));
	}
	return candidates;
}

static void readBkey(const Eeprom &eeprom, FullflashInfo &info) {
	for (const auto &candidate : readBkeyCandidates(eeprom)) {
		if (candidate.size() < 16)
			continue;
		if (isErasedData(candidate.data(), 16))
			continue;

		auto calculatedHash = md5(candidate.data(), 16);
		if (!info.hash.empty() && !std::equal(calculatedHash.begin(), calculatedHash.end(), info.hash.begin()))
			continue;

		info.bkey.assign(candidate.begin(), candidate.begin() + 16);
		if (info.hash.empty())
			info.hash.assign(calculatedHash.begin(), calculatedHash.end());
		return;
	}
}

std::optional<FullflashInfo> getFullflashInfo(const Eeprom &eeprom, const std::vector<uint8_t> &fullflash) {
	auto bootcore = getBootcoreLayout(fullflash);
	if (!bootcore)
		return std::nullopt;

	bool isEgold = bootcore->chipFamily == ChipFamily::EGOLD;
	auto result = isEgold ? readEgoldModel(fullflash) : readModel(fullflash, MODEL_OFFSET);
	if (!result)
		return std::nullopt;

	FullflashInfo &info = *result;
	info.bootcoreVersion = bootcore->version;
	if (bootcore->imeiOffset) {
		const char *imei = (const char *) &fullflash[*bootcore->imeiOffset];
		bool hasImei = std::all_of(imei, imei + 15, [](char digit) { return digit >= '0' && digit <= '9'; });
		if (hasImei)
			info.imei.assign(imei, 15);
	}
	if (!isErasedData(&fullflash[bootcore->hashOffset], 16))
		info.hash.assign(fullflash.begin() + bootcore->hashOffset, fullflash.begin() + bootcore->hashOffset + 16);

	std::vector<uint8_t> block;
	if (info.imei.empty() && eeprom.hasBlock(76)) {
		block = eeprom.readBlock(76);
		decodeImeiBlock(block, false, info.imei);
	}
	if (info.imei.empty() && eeprom.hasBlock(5009)) {
		block = eeprom.readBlock(5009);
		decodeImeiBlock(block, true, info.imei);
	}

	if (eeprom.hasBlock(5122)) {
		block = eeprom.readBlock(5122);
		bool hasSkey = block.size() >= 4 && (!isEgold || readUInt32LE(block.data()) != 0);
		if (hasSkey)
			info.skey.assign(block.begin(), block.begin() + 4);
	}

	readBkey(eeprom, info);

	std::vector<uint8_t> securityBlocks;
	for (uint32_t id : { 5008, 5077, 5121, 5123, 5468 }) {
		if (!eeprom.hasBlock(id))
			continue;

		block = eeprom.readBlock(id);
		if (!isErasedData(block.data(), block.size()))
			securityBlocks.insert(securityBlocks.end(), block.begin(), block.end());
	}
	if (!securityBlocks.empty()) {
		auto securityBlocksMd5 = md5(securityBlocks.data(), securityBlocks.size());
		info.securityBlocksMd5.assign(securityBlocksMd5.begin(), securityBlocksMd5.end());
	}
	return result;
}

static std::vector<uint8_t> readFullflash(const std::string &path) {
	std::vector<uint8_t> data;
	if (!readFile(path, data))
		throw std::runtime_error("Can't read fullflash: " + path);
	return data;
}

static std::optional<SerialNumbers> recoverSerialNumbers(const std::string &path, std::vector<uint8_t> &data) {
	Eeprom eeprom(data);
	auto info = getFullflashInfo(eeprom, data);
	if (!info)
		throw std::runtime_error("Can't recover ESN: unknown fullflash");

	if (info->hash.empty() && info->securityBlocksMd5.empty()) {
		spdlog::info("[otp] Fullflash has no security keys, ESN recovery is not needed");
		return std::nullopt;
	}

	uint32_t esn = 0;
	if (readEsnCache(path, *info, esn)) {
		spdlog::info("[otp] Using cached ESN {}", esnToHex(esn));
		return SerialNumbers { esnToHex(esn), info->imei };
	}

	auto started = std::chrono::steady_clock::now();
	auto [found, recoveredEsn] = recoverEsn(eeprom, *info);
	if (!found)
		throw std::runtime_error("ESN not found: inconsistent fullflash keys");

	auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started);
	spdlog::info("[otp] Recovered ESN {} for IMEI {} in {} s", esnToHex(recoveredEsn), info->imei, elapsed.count());
	try {
		writeEsnCache(path, *info, recoveredEsn);
	} catch (const std::exception &error) {
		spdlog::warn("{}", error.what());
	}
	return SerialNumbers { esnToHex(recoveredEsn), info->imei };
}

Otp buildOtp(const std::vector<uint8_t> &fullflash, const std::string &esn, const std::string &imei) {
	auto bootcore = getBootcoreLayout(fullflash);
	if (!bootcore || bootcore->chipFamily != ChipFamily::EGOLD)
		return { esnToOtp(esn), imeiToOtp(imei) };

	if (!bootcore->flashId) {
		spdlog::warn("[otp] The fullflash has no flash ID, OTP is empty");
		return {};
	}
	return { buildEgoldOtp(*bootcore->flashId, esn, imei), "" };
}

std::optional<Otp> recoverOtp(const std::string &path) {
	auto data = readFullflash(path);
	auto bootcore = getBootcoreLayout(data);
	if (!bootcore)
		throw std::runtime_error("Can't recover OTP: unknown bootcore");
	if (isErasedData(&data[bootcore->hashOffset], 16))
		spdlog::info("[otp] BCORE HASH is erased, using EEPROM keys");

	auto serialNumbers = recoverSerialNumbers(path, data);
	if (!serialNumbers)
		return std::nullopt;
	return buildOtp(data, serialNumbers->esn, serialNumbers->imei);
}

}
