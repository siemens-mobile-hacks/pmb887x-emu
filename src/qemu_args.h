#pragma once

#include <optional>
#include <string>
#include <vector>

std::vector<std::string> getQemuClockArguments(
	const std::optional<std::string> &accel,
	const std::optional<std::string> &icount
);

std::vector<std::string> getQemuSerialArguments(
	const std::vector<std::string> &serial,
	bool usartd,
	const std::optional<std::string> &usbIp = std::nullopt,
	bool usbAutoAttach = false
);
