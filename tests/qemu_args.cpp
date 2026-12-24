#include <catch2/catch_test_macros.hpp>

#include "qemu_args.h"

#include <stdexcept>
#include <string>
#include <vector>

TEST_CASE("QEMU clock arguments run device timers on the vCPU by default") {
	CHECK(getQemuClockArguments(std::nullopt, std::nullopt) == std::vector<std::string>{ "-accel", "tcg,vcpu-timers=on,cross-page-links=on" });
}

TEST_CASE("QEMU clock arguments pass a custom accelerator unchanged") {
	CHECK(getQemuClockArguments("tcg,thread=single", std::nullopt) == std::vector<std::string>{ "-accel", "tcg,thread=single" });
}

TEST_CASE("QEMU clock arguments with icount drop vCPU timers") {
	std::vector<std::string> expected = { "-accel", "tcg", "-icount", "shift=3,sleep=off" };
	CHECK(getQemuClockArguments(std::nullopt, "shift=3,sleep=off") == expected);
}

TEST_CASE("QEMU UART arguments give an unnamed port the first serial slot") {
	using Args = std::vector<std::string>;
	CHECK(getQemuSerialArguments({ "/dev/a,b" }, false) ==
		Args{ "-chardev", "serial,id=console,path=/dev/a,,b", "-serial", "chardev:console" });
	CHECK(getQemuSerialArguments({ "stdio" }, false) ==
		Args{ "-chardev", "stdio,id=console", "-serial", "chardev:console" });
	CHECK(getQemuSerialArguments({ "chardev:debug" }, false) == Args{ "-serial", "chardev:debug" });
}

TEST_CASE("QEMU UART arguments connect usartd to USART0") {
#ifdef _WIN32
	std::string socket = "socket,id=USART0,host=127.0.0.1,port=11111";
#else
	std::string socket = "socket,id=USART0,path=/tmp/siemens.sock";
#endif
	CHECK(getQemuSerialArguments({}, true) == std::vector<std::string>{ "-chardev", socket, "-serial", "none" });
}

TEST_CASE("QEMU UART arguments bind each named port independently of order") {
	using Args = std::vector<std::string>;
	CHECK(getQemuSerialArguments({ "USIF=/dev/a=b,c", "USART1=pty", "stdio" }, false) == Args{
		"-chardev", "serial,id=USIF,path=/dev/a=b,,c",
		"-chardev", "pty,id=USART1",
		"-chardev", "stdio,id=console", "-serial", "chardev:console"
	});
	CHECK(getQemuSerialArguments({ "USART0=COM4" }, false) ==
		Args{ "-chardev", "serial,id=USART0,path=COM4", "-serial", "none" });
	CHECK(getQemuSerialArguments({ "UART2=pty" }, false) == Args{ "-chardev", "pty,id=UART2" });
	CHECK(getQemuSerialArguments({ "USART1=null" }, false) == Args{ "-chardev", "null,id=USART1" });
	CHECK(getQemuSerialArguments({ "tcp:localhost:1234,server=on" }, false) ==
		Args{ "-serial", "tcp:localhost:1234,server=on" });
}

TEST_CASE("QEMU UART arguments reject invalid or duplicate assignments") {
	CHECK_THROWS_AS(getQemuSerialArguments({ "USART2=pty" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "USIF=" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "stdio", "null" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "stdio", "USART0=null" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "stdio" }, true), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "USIF=pty", "USIF=null" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "USART0=pty" }, true), std::invalid_argument);
}

TEST_CASE("QEMU serial arguments keep USB independent of UART slots") {
	using Args = std::vector<std::string>;
	CHECK(getQemuSerialArguments({ "USB=tcp:localhost:1234,server=on", "stdio" }, false) == Args{
		"-object", "usb-slave-virtual,id=usb-host",
		"-object", "usb-virtual-serial,id=usb-serial,host=usb-host,path=tcp:localhost:1234,,server=on",
		"-chardev", "stdio,id=console", "-serial", "chardev:console",
		"-global", "usb-slave-port.host=usb-host"
	});
	CHECK(getQemuSerialArguments({ "USART1=pty" }, false, "127.0.0.1:3240", true) == Args{
		"-chardev", "pty,id=USART1",
		"-object", "usb-slave-usbip,id=usb-host,listen=127.0.0.1:3240,auto-attach=on",
		"-global", "usb-slave-port.host=usb-host"
	});
}

TEST_CASE("QEMU USB/IP supports a free port with or without a local client") {
	using Args = std::vector<std::string>;
	CHECK(getQemuSerialArguments({}, false, "127.0.0.1:0", false) == Args{
		"-object", "usb-slave-usbip,id=usb-host,listen=127.0.0.1:0", "-global", "usb-slave-port.host=usb-host"
	});
	CHECK(getQemuSerialArguments({}, false, "127.0.0.1:0", true) == Args{
		"-object", "usb-slave-usbip,id=usb-host,listen=127.0.0.1:0,auto-attach=on", "-global", "usb-slave-port.host=usb-host"
	});
	CHECK(getQemuSerialArguments({}, false, std::nullopt, true).empty());
}

TEST_CASE("QEMU serial arguments reject conflicting USB backends") {
	CHECK_THROWS_AS(getQemuSerialArguments({ "USB=" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "USB=pty", "USB=null" }, false), std::invalid_argument);
	CHECK_THROWS_AS(getQemuSerialArguments({ "USB=pty" }, false, "127.0.0.1:3240"), std::invalid_argument);
}

TEST_CASE("QEMU Bluetooth arguments connect an H4 controller") {
	using Args = std::vector<std::string>;
	CHECK(getQemuBluetoothArguments({}) == Args{
		"-chardev", "hci-virtual,id=bt-hci", "-global", "brf6150.hci=bt-hci"
	});
	CHECK(getQemuBluetoothArguments({ .vhci = true, .lan = "192.168.1.2" }) == Args{
		"-chardev", "hci-virtual,host=192.168.1.2,id=bt-hci", "-global", "brf6150.hci=bt-hci",
		"-object", "bt-vhci,id=bt-host,host=192.168.1.2"
	});
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .socket = "/tmp/bt", .lan = "192.168.1.2" }), std::invalid_argument);
	CHECK(getQemuBluetoothArguments({ .socket = "/tmp/bt,0" }) == Args{
		"-chardev", "socket,path=/tmp/bt,,0,id=bt-hci", "-global", "brf6150.hci=bt-hci"
	});
	CHECK(getQemuBluetoothArguments({ .rootcanal = "localhost:6402", .usbIp = "127.0.0.1:3241", .usbAutoAttach = true }) == Args{
		"-chardev", "socket,nodelay=on,host=localhost,port=6402,id=bt-hci", "-global", "brf6150.hci=bt-hci",
		"-global", "brf6150.hci-address-extension=on",
		"-chardev", "socket,nodelay=on,host=localhost,port=6402,id=bt-usb-hci",
		"-object", "usb-slave-usbip,id=bt-ip,listen=127.0.0.1:3241,auto-attach=on",
		"-object", "usb-slave-bluetooth,id=bt-usb,host=bt-ip,chardev=bt-usb-hci"
	});
}

TEST_CASE("QEMU Bluetooth random addressing only applies to the built-in phone controller") {
	using Args = std::vector<std::string>;
	CHECK(getQemuBluetoothArguments({ .vhci = true, .randomAddress = true }) == Args{
		"-chardev", "hci-virtual,random-address=on,id=bt-hci", "-global", "brf6150.hci=bt-hci",
		"-object", "bt-vhci,id=bt-host"
	});
	CHECK(getQemuBluetoothArguments({ .usbIp = "127.0.0.1:3241", .randomAddress = true }) == Args{
		"-chardev", "hci-virtual,random-address=on,id=bt-hci", "-global", "brf6150.hci=bt-hci",
		"-chardev", "hci-virtual,id=bt-usb-hci",
		"-object", "usb-slave-usbip,id=bt-ip,listen=127.0.0.1:3241",
		"-object", "usb-slave-bluetooth,id=bt-usb,host=bt-ip,chardev=bt-usb-hci"
	});
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .hci = "hci1", .randomAddress = true }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .socket = "/tmp/bt", .randomAddress = true }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .rootcanal = "localhost:6402", .randomAddress = true }), std::invalid_argument);
}

TEST_CASE("QEMU Bluetooth arguments dedicate one Linux controller to the radio") {
	using Args = std::vector<std::string>;
	CHECK(getQemuBluetoothArguments({ .hci = "hci12" }) == Args{
		"-chardev", "hci-linux,adapter=hci12,id=bt-hci",
		"-global", "brf6150.hci=bt-hci", "-global", "brf6150.external-radio=on"
	});
	for (const auto *adapter : { "hci1,fd=4", "hci65535", "hci4294967296" })
		CHECK_THROWS_AS(getQemuBluetoothArguments({ .hci = adapter }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .hci = "hci1", .usbIp = "localhost:3241" }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .hci = "hci1", .socket = "/tmp/bt" }), std::invalid_argument);
}

TEST_CASE("QEMU Bluetooth arguments reject conflicting controllers") {
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .socket = "/tmp/bt", .rootcanal = "localhost:6402" }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .vhci = true, .socket = "/tmp/bt" }), std::invalid_argument);
	CHECK_THROWS_AS(getQemuBluetoothArguments({ .vhci = true, .usbIp = "localhost:3241" }), std::invalid_argument);
}

TEST_CASE("QEMU camera arguments create one video input backend") {
	using Args = std::vector<std::string>;

	CHECK(getQemuCameraArguments("webcam") == Args{ "-object", "videodev-webcam,id=camera0" });
	CHECK(getQemuCameraArguments("image:/tmp/a,b.png") == Args{
		"-object", "videodev-image,id=camera0,file=/tmp/a,,b.png"
	});
	CHECK(getQemuCameraArguments("video:/tmp/clip,1.mp4") == Args{
		"-object", "videodev-video,id=camera0,file=/tmp/clip,,1.mp4"
	});
	CHECK_THROWS_AS(getQemuCameraArguments("image:"), std::invalid_argument);
	CHECK_THROWS_AS(getQemuCameraArguments("photo.png"), std::invalid_argument);
}
