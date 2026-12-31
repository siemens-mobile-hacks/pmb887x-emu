#include <catch2/catch_test_macros.hpp>

#include "crypto/md5.h"
#include "siemens/crypto.h"
#include "siemens/eeprom.h"
#include "siemens/esn.h"
#include "siemens/fullflash.h"
#include "siemens/identity.h"
#include "siemens/otp.h"
#include "siemens/recalc.h"
#include "utils/binary.h"
#include "utils/file.h"
#include "utils/temp_file.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

static const size_t MODEL_OFFSET = 0x8FC70;
static const size_t VENDOR_OFFSET = 0x8FC80;
static const size_t VENDOR_OFFSETS[] = { 0x220, 0x880, 0xC80, VENDOR_OFFSET };
static const size_t X65_PARTITION_SIZE = 0x20000;
static const size_t X65_ENTRY_SIZE = 16;
static const uint32_t ENTRY_VALID = 0xFFFFFFC0;

static std::vector<uint8_t> makeFullflash(
	uint8_t bootcoreMajor,
	uint8_t bootcoreMinor,
	const std::string &vendor,
	const std::string &model,
	const std::string &imei,
	const std::array<uint8_t, 16> &hash
) {
	std::vector<uint8_t> fullflash(VENDOR_OFFSET + 16, 0xFF);
	writeUInt32LE(&fullflash[0x3C], 0x544B4A43);

	size_t interfaceOffset = bootcoreMajor == 2 ? 0x200 : 0x1200;
	fullflash[interfaceOffset] = bootcoreMinor;
	fullflash[interfaceOffset + 1] = bootcoreMajor;
	writeUInt16LE(&fullflash[interfaceOffset + 2], 0x534C);

	size_t hashOffset;
	size_t imeiOffset;
	if (bootcoreMajor == 3) {
		hashOffset = 0x3E400;
		imeiOffset = 0x3E410;
	} else if (bootcoreMinor == 2) {
		hashOffset = 0x23C;
		imeiOffset = 0x660;
	} else {
		hashOffset = 0x238;
		imeiOffset = 0x65C;
	}

	std::copy(hash.begin(), hash.end(), fullflash.begin() + hashOffset);
	std::copy(imei.begin(), imei.end(), fullflash.begin() + imeiOffset);
	std::copy(model.begin(), model.end(), fullflash.begin() + MODEL_OFFSET);
	fullflash[MODEL_OFFSET + model.size()] = 0;
	std::copy(vendor.begin(), vendor.end(), fullflash.begin() + VENDOR_OFFSET);
	fullflash[VENDOR_OFFSET + vendor.size()] = 0;
	return fullflash;
}

static std::vector<uint8_t> makeX65EelitePartition(uint32_t id, const std::vector<uint8_t> &data) {
	std::vector<uint8_t> eeprom(X65_PARTITION_SIZE, 0xFF);
	std::copy_n("EELITE", 6, eeprom.begin());
	eeprom[6] = 0;
	eeprom[7] = 0;
	eeprom[10] = 0;
	eeprom[11] = 0;
	eeprom[12] = 0xF0;

	size_t entryOffset = X65_PARTITION_SIZE - X65_ENTRY_SIZE;
	writeUInt32LE(&eeprom[entryOffset], ENTRY_VALID);
	writeUInt32LE(&eeprom[entryOffset + 4], id);
	writeUInt32LE(&eeprom[entryOffset + 8], data.size() + 1);
	writeUInt32LE(&eeprom[entryOffset + 12], X65_ENTRY_SIZE);
	std::copy(data.begin(), data.end(), eeprom.begin() + X65_ENTRY_SIZE);
	return eeprom;
}

static std::filesystem::path getFullflashDirectory() {
	const char *configuredDirectory = getenv("PMB887X_FULLFLASH_DIR");
	if (configuredDirectory != nullptr)
		return configuredDirectory;

	const char *homeDirectory = getenv("HOME");
	if (homeDirectory == nullptr)
		return {};

	return std::filesystem::path(homeDirectory) / "Documents/ff";
}

static std::vector<std::filesystem::path> getFullflashPaths(const std::filesystem::path &directory) {
	std::vector<std::filesystem::path> paths;
	for (const auto &entry : std::filesystem::recursive_directory_iterator(directory)) {
		if (entry.is_regular_file() && entry.path().extension() == ".bin")
			paths.push_back(entry.path());
	}
	std::sort(paths.begin(), paths.end());
	return paths;
}

static bool isImei(const std::string &value) {
	if (value.size() != 15)
		return false;

	return std::all_of(value.begin(), value.end(), [](char digit) { return digit >= '0' && digit <= '9'; });
}

static std::string getExpectedModel(const std::filesystem::path &path) {
	auto stem = path.stem().string();
	size_t versionOffset = stem.rfind('v');
	return versionOffset == std::string::npos ? stem : stem.substr(0, versionOffset);
}

static std::string getExpectedDevice(const std::filesystem::path &path) {
	auto device = "siemens-" + getExpectedModel(path);
	std::transform(device.begin(), device.end(), device.begin(), [](uint8_t value) { return std::tolower(value); });
	return device;
}

TEST_CASE("Bootcore information can be read from a fullflash", "[fullflash]") {
	std::array<uint8_t, 16> hash = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };

	for (auto version : { std::array<uint8_t, 2> { 2, 0 }, { 2, 2 }, { 3, 0 } }) {
		INFO("Bootcore version: " << (uint32_t) version[0] << "." << (uint32_t) version[1]);

		auto data = makeFullflash(version[0], version[1], "SIEMENS", "CX75", "123456789012345", hash);
		std::vector<uint8_t> eepromData;
		SiemensFW::Eeprom eeprom(eepromData);
		auto info = SiemensFW::getFullflashInfo(eeprom, data);
		REQUIRE(info);
		CHECK(info->device == "siemens-cx75");
		CHECK(info->vendor == "SIEMENS");
		CHECK(info->model == "CX75");
		CHECK(info->bootcoreVersion.major == version[0]);
		CHECK(info->bootcoreVersion.minor == version[1]);
		CHECK(info->imei == "123456789012345");
		CHECK(info->hash == std::vector<uint8_t>(hash.begin(), hash.end()));
	}
}

TEST_CASE("Siemens fullflash can be identified without reading the whole file", "[fullflash]") {
	for (size_t offset : VENDOR_OFFSETS) {
		for (const auto &vendor : { std::string("SIEMENS"), std::string("BENQ-SIEMENS") }) {
			std::vector<uint8_t> fullflash(offset + 16);
			std::copy_n("CX75", 4, fullflash.begin() + offset - 16);
			std::copy(vendor.begin(), vendor.end(), fullflash.begin() + offset);
			TempFileCopy file;
			auto path = file.create(fullflash);

			auto info = SiemensFW::probeFullflash(path);
			REQUIRE(info);
			CHECK(info->device == "siemens-cx75");
			CHECK(info->vendor == vendor);
			CHECK(info->model == "CX75");
		}
	}

	std::vector<uint8_t> fullflash(VENDOR_OFFSET + 16);
	std::copy_n("SIEMENS", 7, fullflash.begin() + VENDOR_OFFSET);
	fullflash[VENDOR_OFFSET + 7] = 1;
	TempFileCopy file;
	auto path = file.create(fullflash);
	CHECK_FALSE(SiemensFW::probeFullflash(path));
}

TEST_CASE("Siemens bootcore identity is recalculated without changing the source file", "[fullflash][recalc]") {
	static const std::array<uint8_t, 16> EXPECTED_HASH = { 0x54, 0xF8, 0x0A, 0xC1, 0x2A, 0xCD, 0x94, 0xB2,
		0xF5, 0xCF, 0xFB, 0x9B, 0xF7, 0xE4, 0xD4, 0x93 };
	std::array<uint8_t, 16> hash{};
	std::fill_n(hash.begin(), 4, 0xFF);
	auto fullflash = makeFullflash(3, 0, "SIEMENS", "CX75", "123456789012345", hash);
	fullflash.resize(0x90000, 0xFF);

	auto recalculated = fullflash;
	SiemensFW::Keys keys;
	keys.imei = "490154203237518";
	keys.esn = 0x12345678;
	keys.skey = 12345678;
	keys.masterKeys.fill(12345678);
	REQUIRE(SiemensFW::recalculateFullflash(recalculated, keys));
	auto layout = SiemensFW::getBootcoreLayout(recalculated);
	REQUIRE(layout);
	CHECK(std::equal(EXPECTED_HASH.begin(), EXPECTED_HASH.end(), recalculated.begin() + layout->hashOffset));
	auto imei = std::string(recalculated.begin() + *layout->imeiOffset, recalculated.begin() + *layout->imeiOffset + 15);
	CHECK(imei == "490154203237518");
}

TEST_CASE("Siemens OTP recovery is skipped when the fullflash has no security keys", "[fullflash][recover]") {
	std::array<uint8_t, 16> hash;
	hash.fill(0xFF);
	auto fullflash = makeFullflash(3, 0, "SIEMENS", "CX75", "123456789012345", hash);
	TempFileCopy file;
	auto path = file.create(fullflash);

	CHECK_FALSE(SiemensFW::recoverOtp(path));
}

TEST_CASE("Siemens keys are used from EEPROM when the bootcore hash is erased", "[fullflash][recover][recalc]") {
	static const std::vector<uint8_t> DEFAULT_BKEY = { 0x20, 0x62, 0x67, 0x0E, 0x09, 0x53, 0x7A, 0x7F,
		0xE0, 0x79, 0x46, 0x2A, 0x0E, 0xC9, 0x81, 0x68 };
	static const size_t EELITE_OFFSET = 0x40000;
	std::array<uint8_t, 16> hash;
	hash.fill(0xFF);
	auto fullflash = makeFullflash(2, 2, "SIEMENS", "CX75", "490154203237518", hash);
	fullflash.resize(0xA0000, 0xFF);

	auto eelite = makeX65EelitePartition(320, DEFAULT_BKEY);
	std::copy(eelite.begin(), eelite.end(), fullflash.begin() + EELITE_OFFSET);
	TempFileCopy file;
	auto path = file.create(fullflash);
	auto otp = SiemensFW::recoverOtp(path);
	std::filesystem::remove(path + ".esn");
	REQUIRE(otp);
	CHECK(otp->otp0 == "4AB3C31100000000");
	CHECK(otp->otp1 == "94104502237315FF");

	eelite = makeX65EelitePartition(320, std::vector<uint8_t>(16, 0x11));
	std::copy(eelite.begin(), eelite.end(), fullflash.begin() + EELITE_OFFSET);
	auto bootcore = std::vector<uint8_t>(fullflash.begin(), fullflash.begin() + EELITE_OFFSET);
	SiemensFW::Keys keys;
	keys.imei = "490154203237518";
	keys.esn = 0x12345678;
	keys.skey = 12345678;
	auto result = SiemensFW::recalculateFullflash(fullflash, keys);
	REQUIRE(result);
	CHECK(result->changed);
	CHECK(SiemensFW::Eeprom(fullflash).readBlock(320) == DEFAULT_BKEY);
	CHECK(std::equal(bootcore.begin(), bootcore.end(), fullflash.begin()));
}

static void writeChecksum(uint8_t *data, size_t size) {
	uint8_t sum = 0;
	uint8_t xorValue = 0;
	for (size_t index = 0; index < size; index++) {
		sum += data[index];
		xorValue ^= data[index];
	}
	data[size] = sum;
	data[size + 1] = xorValue;
}

static void writeEgoldPartition(
	uint8_t *partition,
	uint32_t cpuAddress,
	const std::string &name,
	const std::map<uint32_t, std::vector<uint8_t>> &blocks
) {
	std::copy(name.begin(), name.end(), partition + 0x82);
	writeUInt16LE(partition + 0x80, 0xFEFE);
	writeUInt16LE(partition + 0x8E, 0xFEFE);

	size_t dataOffset = 0x90;
	uint8_t *entry = partition + 0x10000;
	for (const auto &[id, data] : blocks) {
		entry -= 12;
		entry[0] = 0xFC;
		writeUInt16LE(entry + 2, data.size());
		writeUInt32LE(entry + 4, cpuAddress + dataOffset);
		writeUInt16LE(entry + 8, id);
		entry[10] = 0;
		entry[11] = 0xFC;
		std::copy(data.begin(), data.end(), partition + dataOffset);
		dataOffset += data.size();
	}
}

static std::vector<uint8_t> makeEgoldFullflash(
	const std::map<uint32_t, std::vector<uint8_t>> &liteBlocks,
	const std::map<uint32_t, std::vector<uint8_t>> &fullBlocks
) {
	static const size_t BOOTCORE_OFFSET = 0x600000;

	std::vector<uint8_t> fullflash(BOOTCORE_OFFSET + 0x80000, 0xFF);
	writeUInt32LE(&fullflash[BOOTCORE_OFFSET + 0x204], 0x534C0100);
	std::fill_n(fullflash.begin() + BOOTCORE_OFFSET + 0x30C, 32, 0);
	std::copy_n("C60", 3, fullflash.begin() + BOOTCORE_OFFSET + 0x30C);
	std::copy_n("SIEMENS", 7, fullflash.begin() + BOOTCORE_OFFSET + 0x31C);
	writeUInt32LE(&fullflash[BOOTCORE_OFFSET + 0x7FE26], 0x22120001);
	writeEgoldPartition(&fullflash[0x5C0000], 0x7C0000, "EELITE", liteBlocks);
	writeEgoldPartition(&fullflash[0x5D0000], 0x7D0000, "EEFULL", fullBlocks);
	return fullflash;
}

TEST_CASE("EGOLD fullflash is identified and its OTP is recovered from the EEPROM", "[fullflash][recover][egold]") {
	static const std::string IMEI = "490154203237518";
	static const uint32_t ESN = 0x00001234;
	auto key = SiemensFW::buildEepromKey(ESN, IMEI);

	std::vector<uint8_t> block5008(0xE0, 0x5A);
	writeChecksum(&block5008[8], 0x16);
	writeChecksum(&block5008[0x28], 0xB0);
	SiemensFW::cipherEncrypt(&block5008[0], 0x20, key.data());
	SiemensFW::cipherEncrypt(&block5008[0x20], 0xC0, key.data());

	std::vector<uint8_t> block5077(0xE8, 0xFF);
	std::fill_n(block5077.begin() + 0xE2, 6, 0);
	writeChecksum(&block5077[8], 0xD8);
	SiemensFW::cipherEncrypt(block5077.data(), block5077.size(), key.data());

	auto fullflash = makeEgoldFullflash({
		{ 52, std::vector<uint8_t>(146, 0x01) },
		{ 76, { 0x95, 0xF7, 0x4A, 0x96, 0x2E, 0xBE, 0xFF, 0x68, 0xC0, 0x5F } },
	}, {
		{ 5008, block5008 },
		{ 5077, block5077 },
		{ 5122, std::vector<uint8_t>(6) },
	});

	TempFileCopy file;
	auto path = file.create(fullflash);
	auto info = SiemensFW::probeFullflash(path);
	REQUIRE(info);
	CHECK(info->device == "siemens-c60");

	auto otp = SiemensFW::recoverOtp(path);
	std::filesystem::remove(path + ".esn");
	REQUIRE(otp);
	CHECK(otp->otp0 == SiemensFW::buildEgoldOtp({ 0x0001, { 0x227E } }, "00001234", IMEI));
	CHECK(otp->otp1.empty());

	uint8_t *block5008Entry = &fullflash[0x5E0000 - 12];
	block5008Entry[0] = 0xF0;
	block5008Entry[11] = 0xF0;
	TempFileCopy fileWithoutBlock5008;
	path = fileWithoutBlock5008.create(fullflash);
	otp = SiemensFW::recoverOtp(path);
	std::filesystem::remove(path + ".esn");
	REQUIRE(otp);
	CHECK(otp->otp0 == SiemensFW::buildEgoldOtp({ 0x0001, { 0x227E } }, "00001234", IMEI));
}

TEST_CASE("EGOLD block 5123 keeps its size and gets a copy of block 5121", "[fullflash][recalc][egold]") {
	struct BlockFormat {
		std::vector<uint8_t> value;
		size_t copyOffset;
	};
	static const std::vector<BlockFormat> FORMATS = {
		{ { 0x7F, 0x1F, 0xFF, 0xFF }, 4 },
		{ { 0x0A, 0x1F, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0 }, 4 },
		{ { 0x0A, 0x1F, 0xFF, 0xFF, 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, 5 },
	};

	for (const auto &[value, copyOffset] : FORMATS) {
		INFO("Block size: " << value.size());
		auto fullflash = makeEgoldFullflash({}, { { 5121, std::vector<uint8_t>(0x38) }, { 5123, value } });
		SiemensFW::Keys keys;
		keys.imei = "490154203237518";
		keys.esn = 0x12345678;
		keys.skey = 12345678;
		REQUIRE(SiemensFW::recalculateFullflash(fullflash, keys));

		SiemensFW::Eeprom eeprom(fullflash);
		auto expected = value;
		if (value.size() > copyOffset) {
			auto block5121 = eeprom.readBlock(5121);
			std::copy_n(block5121.begin(), 8, expected.begin() + copyOffset);
		}
		CHECK(eeprom.readBlock(5123) == expected);
	}
}

TEST_CASE("Given ESN and IMEI are placed into the OTP areas of the detected chip", "[fullflash][identity][egold]") {
	static const std::string ESN = "12345678";
	static const std::string IMEI = "490154203237518";

	TempFileCopy file;
	auto path = file.create(makeEgoldFullflash({}, {}));
	auto egold = SiemensFW::prepareIdentity(path, SiemensFW::IdentityMode::GIVEN, ESN, IMEI);
	CHECK(egold.otp.otp0 == "00000000C2BB6F23FFFFFFFFFFFFFFFF94104502237315FF");
	CHECK(egold.otp.otp1.empty());
	CHECK_FALSE(egold.patchedFullflash);
	CHECK(SiemensFW::probeFlashId(path) == "0001:227E:2212:2200");

	auto intelFullflash = makeEgoldFullflash({}, {});
	writeUInt32LE(&intelFullflash[0x67FE26], 0x88540089);
	TempFileCopy intelFile;
	path = intelFile.create(intelFullflash);
	auto intel = SiemensFW::prepareIdentity(path, SiemensFW::IdentityMode::GIVEN, ESN, IMEI);
	CHECK(intel.otp.otp0 == "00000000C6FBC58194104502237315FF");
	CHECK(SiemensFW::probeFlashId(path) == "0089:8854:0000:0000");

	auto withoutFullflash = SiemensFW::prepareIdentity("", SiemensFW::IdentityMode::RECOVER, ESN, IMEI);
	CHECK(withoutFullflash.otp.otp0 == "4AB3C31100000000");
	CHECK(withoutFullflash.otp.otp1 == "94104502237315FF");
}

TEST_CASE("EGOLD recalculation replaces HASH, BKEY and security blocks only", "[fullflash][recalc][egold]") {
	static const std::vector<uint8_t> DEFAULT_BKEY = { 0x20, 0x62, 0x67, 0x0E, 0x09, 0x53, 0x7A, 0x7F,
		0xE0, 0x79, 0x46, 0x2A, 0x0E, 0xC9, 0x81, 0x68 };
	static const std::vector<uint8_t> DEFAULT_HASH = { 0x54, 0xF8, 0x0A, 0xC1, 0x2A, 0xCD, 0x94, 0xB2,
		0xF5, 0xCF, 0xFB, 0x9B, 0xF7, 0xE4, 0xD4, 0x93 };
	static const size_t HASH_OFFSET = 0x600330;

	std::vector<uint8_t> block52(146, 0x01);
	auto fullflash = makeEgoldFullflash({
		{ 52, block52 },
		{ 76, std::vector<uint8_t>(10) },
	}, {
		{ 5008, std::vector<uint8_t>(0xE0) },
		{ 5009, std::vector<uint8_t>(10) },
		{ 5077, std::vector<uint8_t>(0xE8) },
		{ 5121, std::vector<uint8_t>(0x38) },
		{ 5122, std::vector<uint8_t>(6) },
		{ 5123, { 0x0A, 0x1F, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0 } },
	});
	std::fill_n(fullflash.begin() + HASH_OFFSET, 16, 0);

	SiemensFW::Keys keys;
	keys.imei = "490154203237518";
	keys.esn = 0x12345678;
	keys.skey = 12345678;
	keys.masterKeys.fill(12345678);
	auto result = SiemensFW::recalculateFullflash(fullflash, keys);
	REQUIRE(result);
	CHECK(result->complete);
	CHECK(result->changed);

	SiemensFW::Eeprom eeprom(fullflash);
	auto info = SiemensFW::getFullflashInfo(eeprom, fullflash);
	REQUIRE(info);
	CHECK(std::equal(DEFAULT_HASH.begin(), DEFAULT_HASH.end(), fullflash.begin() + HASH_OFFSET));
	CHECK(info->bkey == DEFAULT_BKEY);
	CHECK(info->imei == keys.imei);
	CHECK(readUInt32LE(info->skey.data()) == keys.skey);
	CHECK(eeprom.readBlock(52) == block52);

	auto repeated = SiemensFW::recalculateFullflash(fullflash, keys);
	REQUIRE(repeated);
	CHECK_FALSE(repeated->changed);
}

TEST_CASE("EGOLD fullflash with an erased bootcore uses only EEPROM keys", "[fullflash][recalc][egold]") {
	static const size_t BOOTCORE_OFFSET = 0x600000;
	static const size_t BOOTCORE_SIZE = 0x10000;

	auto fullflash = makeEgoldFullflash({ { 76, std::vector<uint8_t>(10) } }, { { 5122, std::vector<uint8_t>(6) } });
	std::fill_n(fullflash.begin() + BOOTCORE_OFFSET, BOOTCORE_SIZE, 0xFF);
	CHECK_FALSE(SiemensFW::getBootcoreLayout(fullflash));

	std::fill_n(fullflash.begin() + BOOTCORE_OFFSET + 0x7FF70, 32, 0);
	std::copy_n("SL55", 4, fullflash.begin() + BOOTCORE_OFFSET + 0x7FF70);
	std::copy_n("SIEMENS", 7, fullflash.begin() + BOOTCORE_OFFSET + 0x7FF80);

	SiemensFW::Keys keys;
	keys.imei = "490154203237518";
	keys.esn = 0x12345678;
	keys.skey = 12345678;
	auto result = SiemensFW::recalculateFullflash(fullflash, keys);
	REQUIRE(result);
	CHECK(result->changed);
	CHECK(isErasedData(&fullflash[BOOTCORE_OFFSET], BOOTCORE_SIZE));

	auto info = SiemensFW::getFullflashInfo(SiemensFW::Eeprom(fullflash), fullflash);
	REQUIRE(info);
	CHECK(info->device == "siemens-sl55");
	CHECK(info->imei == keys.imei);
	CHECK(readUInt32LE(info->skey.data()) == keys.skey);
}

TEST_CASE("Siemens ESN cache stores full identity and is validated by HASH or security blocks", "[fullflash][esn]") {
	auto fullflash = (std::filesystem::temp_directory_path() / "pmb887x-emu-esn-cache-test.bin").string();
	std::filesystem::remove(fullflash + ".esn");
	SiemensFW::FullflashInfo info;
	info.imei = "490154203237518";
	info.hash = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
		0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE };
	info.bkey = { 0x89, 0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67,
		0x98, 0xBA, 0xDC, 0xFE, 0x10, 0x32, 0x54, 0x76 };
	info.skey = { 0x10, 0x32, 0x54, 0x76 };
	info.securityBlocksMd5 = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
	SiemensFW::writeEsnCache(fullflash, info, 0x12345678);
	CHECK_THROWS_AS(SiemensFW::writeEsnCache(fullflash, info, 0x12345678), std::runtime_error);

	auto cache = toml::parse_file(fullflash + ".esn");
	CHECK(cache["ESN"].value_or(std::string()) == "12345678");
	CHECK(cache["IMEI"].value_or(std::string()) == info.imei);
	CHECK(cache["HASH"].value_or(std::string()) == "0123456789ABCDEF1032547698BADCFE");
	CHECK(cache["BKEY"].value_or(std::string()) == "89ABCDEF0123456798BADCFE10325476");
	CHECK(cache["SKEY"].value_or(std::string()) == "10325476");

	uint32_t esn = 0;
	REQUIRE(SiemensFW::readEsnCache(fullflash, info, esn));
	CHECK(esn == 0x12345678);
	info.hash[0] ^= 0xFF;
	CHECK_FALSE(SiemensFW::readEsnCache(fullflash, info, esn));

	info.hash.clear();
	esn = 0;
	REQUIRE(SiemensFW::readEsnCache(fullflash, info, esn));
	CHECK(esn == 0x12345678);
	info.securityBlocksMd5[0] ^= 0xFF;
	CHECK_FALSE(SiemensFW::readEsnCache(fullflash, info, esn));

	std::filesystem::remove(fullflash + ".esn");
}

TEST_CASE("Bootcore layout rejects truncated data", "[fullflash]") {
	std::vector<uint8_t> fullflash(0x1204, 0xFF);
	writeUInt32LE(&fullflash[0x3C], 0x544B4A43);
	fullflash[0x1200] = 0;
	fullflash[0x1201] = 3;
	writeUInt16LE(&fullflash[0x1202], 0x534C);

	CHECK_FALSE(SiemensFW::getBootcoreLayout(fullflash));
}

TEST_CASE("EELITE block 320 provides BKEY without a bootcore hash", "[fullflash]") {
	std::vector<uint8_t> bkey = { 0x42, 0x54, 0x53, 0x42, 0x01, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	auto eepromData = makeX65EelitePartition(320, bkey);
	SiemensFW::Eeprom eeprom(eepromData);
	std::array<uint8_t, 16> hash;
	hash.fill(0xFF);
	auto fullflash = makeFullflash(3, 0, "SIEMENS", "S68", "358439003424460", hash);
	auto expectedHash = md5(bkey.data(), bkey.size());

	auto info = SiemensFW::getFullflashInfo(eeprom, fullflash);
	REQUIRE(info);
	CHECK(info->bkey == bkey);
	CHECK(info->hash == std::vector<uint8_t>(expectedHash.begin(), expectedHash.end()));
}

TEST_CASE("Fullflash corpus preserves device and available identity invariants", "[fullflash]") {
	auto directory = getFullflashDirectory();
	if (directory.empty() || !std::filesystem::is_directory(directory))
		SKIP("Fullflash corpus is not available: " << directory);

	auto paths = getFullflashPaths(directory);
	REQUIRE_FALSE(paths.empty());
	size_t imeiCount = 0;
	size_t bkeyCount = 0;
	size_t skeyCount = 0;
	size_t hashCount = 0;

	for (const auto &path : paths) {
		INFO("Fullflash: " << std::filesystem::relative(path, directory).string());
		auto probe = SiemensFW::probeFullflash(path.string());
		REQUIRE(probe);
		CHECK(probe->device == getExpectedDevice(path));
		CHECK(probe->model == getExpectedModel(path));

		std::vector<uint8_t> fullflash;
		REQUIRE(readFile(path.string(), fullflash));
		SiemensFW::Eeprom eeprom(fullflash);
		auto info = SiemensFW::getFullflashInfo(eeprom, fullflash);
		REQUIRE(info);
		CHECK(info->device == getExpectedDevice(path));
		CHECK(info->model == getExpectedModel(path));
		if (!info->imei.empty()) {
			CHECK(isImei(info->imei));
			imeiCount++;
		}
		if (!info->bkey.empty())
			bkeyCount++;
		if (!info->skey.empty())
			skeyCount++;
		if (!info->hash.empty())
			hashCount++;
		if (!info->bkey.empty() && !info->hash.empty()) {
			auto calculatedHash = md5(info->bkey.data(), info->bkey.size());
			CHECK(info->hash == std::vector<uint8_t>(calculatedHash.begin(), calculatedHash.end()));
		}
	}

	CHECK(imeiCount > 0);
	CHECK(bkeyCount > 0);
	CHECK(skeyCount > 0);
	CHECK(hashCount > 0);
}

TEST_CASE("EEPROM blocks can be read and written in the fullflash corpus", "[fullflash]") {
	auto directory = getFullflashDirectory();
	if (directory.empty() || !std::filesystem::is_directory(directory))
		SKIP("Fullflash corpus is not available: " << directory);

	auto paths = getFullflashPaths(directory);
	REQUIRE_FALSE(paths.empty());

	for (const auto &path : paths) {
		INFO("Fullflash: " << std::filesystem::relative(path, directory).string());

		std::vector<uint8_t> fullflash;
		REQUIRE(readFile(path.string(), fullflash));

		SiemensFW::Eeprom eeprom(fullflash);
		auto block = eeprom.readBlock(76);
		REQUIRE_FALSE(block.empty());
		block[0] ^= 0xFF;
		CHECK(eeprom.writeBlock(76, block));

		auto updatedBlock = eeprom.readBlock(76);
		CHECK(updatedBlock == block);

		updatedBlock.push_back(0);
		CHECK_THROWS_AS(eeprom.writeBlock(76, updatedBlock), SiemensFW::EepromError);
		CHECK_THROWS_AS(eeprom.readBlock(0xFFFFFFFF), SiemensFW::EepromError);
	}
}
