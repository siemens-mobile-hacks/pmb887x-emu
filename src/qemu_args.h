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

struct BluetoothOptions {
	bool vhci = false;
	std::optional<std::string> hci = std::nullopt;
	std::optional<std::string> socket = std::nullopt;
	std::optional<std::string> rootcanal = std::nullopt;
	std::optional<std::string> usbIp = std::nullopt;
	bool usbAutoAttach = false;
	std::optional<std::string> lan = std::nullopt;
	bool randomAddress = false;
};

std::vector<std::string> getQemuBluetoothArguments(const BluetoothOptions &bt);

std::vector<std::string> getQemuCameraArguments(const std::string &camera);
