#include "qemu_args.h"
#include "utils/process.h"
#include "utils/string.h"

#include <charconv>
#include <filesystem>
#include <set>
#include <stdexcept>

std::vector<std::string> getQemuClockArguments(
	const std::optional<std::string> &accel,
	const std::optional<std::string> &icount
) {
	// Device timers run on the vCPU thread: a sleeping main loop cannot delay them.
	std::string defaultAccel = icount ? "tcg" : "tcg,vcpu-timers=on,cross-page-links=on";
	std::vector<std::string> arguments = { "-accel", accel.value_or(defaultAccel) };
	if (icount) {
		arguments.emplace_back("-icount");
		arguments.emplace_back(*icount);
	}
	return arguments;
}

static std::string usbIpHost(const std::string &id, const std::string &address, bool autoAttach) {
	auto listen = escapeQemuOptionValue(address);
	return "usb-slave-usbip,id=" + id + ",listen=" + listen + (autoAttach ? ",auto-attach=on" : "");
}

/* An unnamed port is the first -serial slot, which the machine gives to the first UART of the SoC. */
static const std::string CONSOLE_PORT = "console";

static const std::set<std::string> KNOWN_SERIAL_PORTS = {
	"USART0", "USART1", "USIF", "UART1", "UART2", "UART3", "USB",
};

std::vector<std::string> getQemuSerialArguments(
	const std::vector<std::string> &serial,
	bool usartd,
	const std::optional<std::string> &usbIp,
	bool usbAutoAttach
) {
	std::vector<std::string> arguments;
	std::set<std::string> ports;
	if (usartd) {
		ports.insert("USART0");
		arguments.emplace_back("-chardev");
		arguments.emplace_back(isWindows() ? "socket,id=USART0,host=127.0.0.1,port=11111" : "socket,id=USART0,path=/tmp/siemens.sock");
		arguments.insert(arguments.end(), { "-serial", "none" });
	}

	for (const auto &spec : serial) {
		auto separator = spec.find_first_of("=,:/\\");
		bool named = separator != std::string::npos && spec[separator] == '=';
		auto port = named ? spec.substr(0, separator) : CONSOLE_PORT;
		auto backend = named ? spec.substr(separator + 1) : spec;
		if (named && !KNOWN_SERIAL_PORTS.contains(port))
			throw std::invalid_argument("Unknown --serial port: " + port);
		if (backend.empty())
			throw std::invalid_argument("Missing --serial backend for " + port);
		if (!ports.insert(port).second)
			throw std::invalid_argument("Duplicate serial connection for " + port);

		if (port == "USB") {
			if (usbIp)
				throw std::invalid_argument("--serial USB=... and --usb-ip are mutually exclusive");
			arguments.insert(arguments.end(), {
				"-object", "usb-slave-virtual,id=usb-host",
				"-object", "usb-virtual-serial,id=usb-serial,host=usb-host,path=" + escapeQemuOptionValue(backend)
			});
			continue;
		}

		std::string chardev;
		if (backend.starts_with("/dev/") || backend.starts_with("COM")) {
			chardev = "serial,id=" + port + ",path=" + escapeQemuOptionValue(backend);
		} else if (backend == "stdio" || backend == "pty" || backend == "null") {
			chardev = backend + ",id=" + port;
		} else if (!named) {
			arguments.insert(arguments.end(), { "-serial", backend });
			continue;
		} else {
			throw std::invalid_argument("Unsupported --serial backend for " + port + ": " + backend);
		}
		arguments.insert(arguments.end(), { "-chardev", chardev });
		if (!named) {
			arguments.insert(arguments.end(), { "-serial", "chardev:" + port });
		} else if (port == "USART0") {
			arguments.insert(arguments.end(), { "-serial", "none" });
		}
	}

	if (ports.contains(CONSOLE_PORT) && ports.contains("USART0"))
		throw std::invalid_argument("--serial without PORT= and USART0 both take the first serial slot");
	if (usbIp)
		arguments.insert(arguments.end(), { "-object", usbIpHost("usb-host", *usbIp, usbAutoAttach) });
	if (usbIp || ports.contains("USB"))
		arguments.insert(arguments.end(), { "-global", "usb-slave-port.host=usb-host" });
	return arguments;
}

std::vector<std::string> getQemuBluetoothArguments(const BluetoothOptions &bt) {
	const auto &[vhci, hci, socket, rootcanal, usbIp, usbAutoAttach, lan, randomAddress] = bt;
	if (socket && rootcanal)
		throw std::invalid_argument("--bt-rootcanal and --bt-socket are mutually exclusive");
	const auto &endpoint = rootcanal ? rootcanal : socket;
	if (lan && (endpoint || hci))
		throw std::invalid_argument("--bt-lan requires the built-in Bluetooth controller");
	if (randomAddress && (endpoint || hci))
		throw std::invalid_argument("--bt-random-address requires the built-in Bluetooth controller");
	if (vhci && (endpoint || usbIp))
		throw std::invalid_argument("--bt-vhci requires exclusive use of the Bluetooth backend");
	if (hci && (vhci || endpoint || usbIp))
		throw std::invalid_argument("--bt-hci requires exclusive use of the Bluetooth backend");

	std::string network = lan ? ",host=" + escapeQemuOptionValue(*lan) : "";
	std::string backend;
	if (hci) {
		if (!hci->starts_with("hci"))
			throw std::invalid_argument("--bt-hci expects an adapter such as hci1");
		constexpr unsigned int HCI_DEV_NONE = 0xffff;
		unsigned int index;
		const char *end = hci->data() + hci->size();
		auto [ptr, error] = std::from_chars(hci->data() + 3, end, index);
		if (error != std::errc{} || ptr != end || index >= HCI_DEV_NONE)
			throw std::invalid_argument("Invalid Bluetooth adapter: " + *hci);
		backend = "hci-linux,adapter=" + *hci;
	} else if (endpoint) {
		auto separator = endpoint->rfind(':');
		if (separator == std::string::npos) {
			backend = "socket,path=" + escapeQemuOptionValue(*endpoint);
		} else {
			backend = "socket,nodelay=on,host=" + escapeQemuOptionValue(endpoint->substr(0, separator)) +
				",port=" + escapeQemuOptionValue(endpoint->substr(separator + 1));
		}
	} else {
		backend = "hci-virtual" + network;
	}

	auto phone = backend;
	if (randomAddress)
		phone += ",random-address=on";
	std::vector<std::string> args = { "-chardev", phone + ",id=bt-hci", "-global", "brf6150.hci=bt-hci" };
	if (vhci)
		args.insert(args.end(), { "-object", "bt-vhci,id=bt-host" + network });
	if (hci)
		args.insert(args.end(), { "-global", "brf6150.external-radio=on" });
	if (rootcanal)
		args.insert(args.end(), { "-global", "brf6150.hci-address-extension=on" });
	if (usbIp) {
		args.insert(args.end(), {
			"-chardev", backend + ",id=bt-usb-hci",
			"-object", usbIpHost("bt-ip", *usbIp, usbAutoAttach),
			"-object", "usb-slave-bluetooth,id=bt-usb,host=bt-ip,chardev=bt-usb-hci"
		});
	}
	return args;
}

std::vector<std::string> getQemuCameraArguments(const std::string &camera) {
	const std::string imagePrefix = "image:";
	const std::string videoPrefix = "video:";
	std::string object;
	if (camera == "webcam") {
		object = "videodev-webcam,id=camera0";
	} else if (camera.starts_with(imagePrefix) && camera.size() > imagePrefix.size()) {
		auto file = std::filesystem::absolute(camera.substr(imagePrefix.size())).string();
		object = "videodev-image,id=camera0,file=" + escapeQemuOptionValue(file);
	} else if (camera.starts_with(videoPrefix) && camera.size() > videoPrefix.size()) {
		auto file = std::filesystem::absolute(camera.substr(videoPrefix.size())).string();
		object = "videodev-video,id=camera0,file=" + escapeQemuOptionValue(file);
	} else {
		throw std::invalid_argument("--camera must be image:FILE, video:FILE or webcam");
	}
	return { "-object", object };
}
