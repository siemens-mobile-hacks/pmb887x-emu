#pragma once

#include <cstdint>
#include <optional>

namespace SiemensFW {

class Eeprom;

std::optional<uint32_t> getCalibrationEsn(const Eeprom &eeprom);
void setCalibrationEsn(Eeprom &eeprom, uint32_t esn);

}
