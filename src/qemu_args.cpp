#include "qemu_args.h"
#include "utils/process.h"
#include "utils/string.h"

#include <charconv>
#include <set>
#include <stdexcept>

#ifdef __linux__
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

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
		auto port = named ? spec.substr(0, separator) : "USART0";
		auto backend = named ? spec.substr(separator + 1) : spec;
		if (port != "USART0" && port != "USART1" && port != "USIF" && port != "USB")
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
		if (port == "USART0")
			arguments.insert(arguments.end(), { "-serial", "none" });
	}

	if (usbIp)
		arguments.insert(arguments.end(), { "-object", usbIpHost("usb-host", *usbIp, usbAutoAttach) });
	if (usbIp || ports.contains("USB"))
		arguments.insert(arguments.end(), { "-global", "usb-slave-port.host=usb-host" });
	return arguments;
}

#ifdef __linux__
static int connectBtvirt() {
	sockaddr_un address = { .sun_family = AF_UNIX, .sun_path = "/tmp/bt-server-bredr" };
	struct stat st;
	if (lstat(address.sun_path, &st) || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid())
		return -1;

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (sockaddr *) &address, sizeof(address)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}
#endif

std::vector<std::string> getQemuBluetoothArguments(const BluetoothOptions &bt, [[maybe_unused]] int *btvirtFd) {
	const auto &[vhci, hci, socket, rootcanal, usbIp, usbAutoAttach] = bt;
	if (socket && rootcanal)
		throw std::invalid_argument("--bt-rootcanal and --bt-socket are mutually exclusive");
	const auto &endpoint = rootcanal ? rootcanal : socket;
	if (vhci && (endpoint || usbIp))
		throw std::invalid_argument("--bt-vhci requires exclusive use of the Bluetooth backend");
	if (hci && (vhci || endpoint || usbIp))
		throw std::invalid_argument("--bt-hci requires exclusive use of the Bluetooth backend");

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
	} else if (vhci) {
		backend = "btvirt-vhci";
#ifdef __linux__
	} else if (usbIp) {
		backend = "btvirt";
	} else if (btvirtFd) {
		*btvirtFd = connectBtvirt();
		if (*btvirtFd < 0)
			return {};
		backend = "socket,fd=" + std::to_string(*btvirtFd);
#else
	} else if (usbIp) {
		throw std::invalid_argument("--bt-usb-ip requires an H4 server on this platform");
#endif
	} else {
		return {};
	}

	std::vector<std::string> args = { "-chardev", backend + ",id=bt-hci", "-global", "brf6150.hci=bt-hci" };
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
