#include "calibration.h"

#include "siemens/eeprom.h"
#include "utils/binary.h"

namespace SiemensFW {

static const uint32_t CALIBRATION_BLOCK_ID = 67;
static const size_t CALIBRATION_BLOCK_SIZE = 0x1F4;
static const size_t FLASH_ID_OFFSET = 10;
static const size_t FLASH_ID_SIZE = 16;
static const size_t ESN_SIZE = 4;

std::optional<uint32_t> getCalibrationEsn(const Eeprom &eeprom) {
	if (!eeprom.hasBlock(CALIBRATION_BLOCK_ID) || eeprom.getBlockSize(CALIBRATION_BLOCK_ID) != CALIBRATION_BLOCK_SIZE)
		return std::nullopt;

	auto block = eeprom.readBlock(CALIBRATION_BLOCK_ID);
	const uint8_t *flashId = &block[FLASH_ID_OFFSET];
	if (isErasedData(flashId, ESN_SIZE))
		return std::nullopt;
	if (!isErasedData(flashId + ESN_SIZE, FLASH_ID_SIZE - ESN_SIZE))
		return std::nullopt;
	return readUInt32LE(flashId);
}

void setCalibrationEsn(Eeprom &eeprom, uint32_t esn) {
	auto block = eeprom.readBlock(CALIBRATION_BLOCK_ID);
	writeUInt32LE(&block[FLASH_ID_OFFSET], esn);
	eeprom.writeBlock(CALIBRATION_BLOCK_ID, block);
}

}
