#include <argparse/argparse.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "board_config.h"
#include "config.h"
#include "qemu_args.h"
#include "siemens/fullflash.h"
#include "siemens/otp.h"
#include "siemens/recalc.h"
#include "utils/file.h"
#include "utils/process.h"
#include "utils/string.h"
#include "utils/temp_file.h"

static std::string detectDevice(const std::string &fullflash);
static std::vector<std::filesystem::path> getBoardDirectories();
static std::filesystem::path getBoardDirectory();
static std::optional<std::filesystem::path> findBoardConfigPath(const std::string &device);
static std::string resolveDeviceAlias(const std::string &device);
static std::string getBoardConfigPath(const std::string &device);
static std::string getQemuBinaryPath();
struct SimOptions {
	std::string source;
	std::string readerName;
	std::string imsi;
	std::string operatorCode;
	std::string ki;
	std::string pin1;
	std::string pin2;
	std::string puk1;
	std::string puk2;
	std::string storage;
};

static std::string getSimDevice(const SimOptions &sim);

struct FlashOptions {
	std::string otp0;
	std::string otp1;
	std::string otp0File;
	std::string otp1File;
	std::string efaFile;
};

static constexpr char DEFAULT_IMEI[] = "490154203237518";
static constexpr char DEFAULT_ESN[] = "12345678";
static constexpr unsigned GSM_CELLS_MAX = 8;
static constexpr char GSM_ROAMING_ARFCN[] = "600";
static constexpr char GSM_BUILTIN_ARFCN[] = "512";
static constexpr size_t GSM_ARFCN_DIGITS_MAX = 4;

static bool isDigits(const std::string &text) {
	return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

int main(int argc, char *argv[]) {
	TempFileCopy fullflashCopy;

	spdlog::set_pattern("[%H:%M:%S.%e] [%^%l%$] %v");
	spdlog::flush_on(spdlog::level::info);

	argparse::ArgumentParser program("pmb887x-emu", PROJECT_VERSION);
	program.add_description("Generic emulator for PMB887X-based mobile phones.");
	program.add_epilog("Arguments after -- are passed to QEMU unchanged.");

	program.add_group("Main options");

	program.add_argument("-d", "--device")
		.help("Device name or path to a custom board TOML file (detected from the fullflash by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("-f", "--fullflash")
		.help("Path to the fullflash.bin file")
		.default_value("")
		.nargs(1);

	program.add_argument("--rw")
		.help("Allow writing to fullflash.bin (dangerous!)")
		.default_value(false)
		.implicit_value(true);

	program.add_group("OTP options");

	program.add_argument("--flash-otp0")
		.help("NOR flash OTP0 data in HEX")
		.nargs(1)
		.default_value("");

	program.add_argument("--flash-otp1")
		.help("NOR flash OTP1 data in HEX")
		.nargs(1)
		.default_value("");

	program.add_argument("--flash-otp0-file")
		.help("Raw NOR flash OTP0 file")
		.nargs(1)
		.default_value("");

	program.add_argument("--flash-otp1-file")
		.help("Raw NOR flash OTP1 file")
		.nargs(1)
		.default_value("");

	program.add_argument("--flash-efa-file")
		.help("Raw NOR flash EFA file")
		.nargs(1)
		.default_value("");


	program.add_argument("--siemens-esn")
		.help("Siemens flash ESN (HEX)")
		.nargs(1)
		.default_value(DEFAULT_ESN);

	program.add_argument("--siemens-imei")
		.help("Siemens flash IMEI (number)")
		.nargs(1)
		.default_value(DEFAULT_IMEI);

	program.add_argument("--siemens-recalc")
		.help("Recalculate the fullflash security keys instead of recovering its original OTP")
		.default_value(false)
		.implicit_value(true);

	program.add_group("SIM options");

	program.add_argument("--sim")
		.help("SIM source: virtual, none, or reader")
		.nargs(1)
		.default_value("virtual");

	program.add_argument("--sim-reader-name")
		.help("Exact PC/SC reader name for --sim reader (uses the first reader with a card by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-imsi")
		.help("Virtual SIM IMSI (operator prefix plus subscriber digits, up to 15 digits total)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-operator")
		.help("Virtual SIM operator code as MCC+MNC (5 or 6 decimal digits)")
		.nargs(1)
		.default_value("00101");

	program.add_argument("--sim-ki")
		.help("Virtual SIM Ki for the 3GPP XOR test algorithm (32 hex digits; 000102...0F by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-pin1")
		.help("Enable virtual SIM PIN1 with this value (4 to 8 digits)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-pin2")
		.help("Virtual SIM PIN2 (4 to 8 digits; 0000 by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-puk1")
		.help("Virtual SIM PUK1 (8 digits; 12345678 by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-puk2")
		.help("Virtual SIM PUK2 (8 digits; 12345678 by default)")
		.nargs(1)
		.default_value("");

	program.add_argument("--sim-storage")
		.help("JSON file that keeps virtual SIM contents and PIN state between runs")
		.nargs(1)
		.default_value("");

	program.add_group("Memory card options");

	program.add_argument("--sdcard")
		.help("SD card image, or a directory presented as a writable FAT16 card")
		.nargs(1);
	program.add_argument("--sdcard-type")
		.help("Card in the slot: sd or mmc (kind by size), or a fixed kind: sdsc, sdhc, sdxc, mmc3, mmc4")
		.choices("sd", "mmc", "sdsc", "sdhc", "sdxc", "mmc3", "mmc4")
		.nargs(1);
	program.add_argument("--sdcard-state")
		.help("JSON file that keeps the card password and write protection between runs")
		.nargs(1);

	program.add_group("Startup options");

	program.add_argument("--startup")
		.help("Startup scenario from the board config")
		.nargs(1)
		.default_value("ONLINE");

	program.add_group("Accessory options");

	program.add_argument("--accessory")
		.help("Accessory from the board config plugged into the system connector")
		.nargs(1);

	program.add_group("Camera options");

	program.add_argument("--camera")
		.help("Picture in front of the camera lens: image:FILE.png, video:FILE or webcam")
		.nargs(1);

	program.add_group("GSM options");

	auto &gsmNetwork = program.add_mutually_exclusive_group();
	gsmNetwork.add_argument("--gsm-osmotrx")
		.help("Act as the transceiver of osmo-bts-trx: HOST:PORT for the CLOCK, TRXC, and TRXD ports PORT..PORT+2")
		.nargs(1);
	gsmNetwork.add_argument("--gsm-trxmux")
		.help("Join the cell of a TRX multiplexer shared by several emulators: HOST:PORT")
		.nargs(1);
	gsmNetwork.add_argument("--gsm-off")
		.help("No GSM network: the phone receives no signal")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("--gsm-arfcn")
		.help("Channel of the built-in cell: a GSM850, GSM900, or DCS1800 ARFCN, or PCS1900 with --gsm-pcs1900 (default 512)")
		.nargs(1);
	program.add_argument("--gsm-pcs1900")
		.help("--gsm-arfcn is a PCS1900 channel")
		.default_value(false)
		.implicit_value(true);
	program.add_argument("--gsm-gsmtap")
		.help("Send the built-in cell's air traffic as GSMTAP to HOST, UDP port 4729")
		.nargs(1);
	program.add_argument("--gsm-attach-reject")
		.help("The built-in cell rejects every GPRS attach with this GMM cause")
		.scan<'u', unsigned>()
		.nargs(1);
	program.add_argument("--gsm-access-reject")
		.help("The built-in cell rejects the first N requests for a dedicated channel")
		.scan<'u', unsigned>()
		.nargs(1);
	program.add_argument("--gsm-ccch-timeslots")
		.help("The built-in cell carries a CCCH on N timeslots, 1 to 4 (default 1, combined with SDCCH/4)")
		.scan<'u', unsigned>()
		.nargs(1);
	program.add_argument("--gsm-trxmux-cells")
		.help("Join N cells of the TRX multiplexer at once (default 1)")
		.scan<'u', unsigned>()
		.nargs(1);
	program.add_argument("--gsm-roaming")
		.help("Add a cell of another operator that rejects the SIM: PLMN[:ARFCN], ARFCN 600 by default")
		.append()
		.nargs(1);

	program.add_group("Serial options");

	program.add_argument("--serial")
		.help("Connect [PORT=]BACKEND to the first UART (default), USART0, USART1, USIF, UART1, UART2, UART3 or USB")
		.append()
		.nargs(1);

	BluetoothOptions bt;
#ifdef __linux__
	program.add_argument("--bt-hci")
		.help("Take exclusive control of a Linux Bluetooth adapter such as hci1")
		.nargs(1);

	program.add_argument("--bt-vhci")
		.help("Create a virtual Linux Bluetooth adapter")
		.store_into(bt.vhci);
#endif

	program.add_argument("--bt-random-address")
		.help("Use a random Bluetooth address for this run with the built-in controller")
		.store_into(bt.randomAddress);

	program.add_argument("--bt-lan")
		.help("Use the specified local IPv4 address for Bluetooth Classic discovery on a LAN")
		.nargs(1);

	program.add_argument("--bt-usb-ip")
		.help("Export a Bluetooth adapter on the same virtual network over USB/IP on HOST:PORT")
		.nargs(1);

	program.add_argument("--bt-rootcanal")
		.help("Connect to a RootCanal H4 server with address programming support on HOST:PORT")
		.nargs(1);

	program.add_argument("--bt-socket")
		.help("Connect the Bluetooth controller to an H4 Unix socket or TCP HOST:PORT")
		.nargs(1);

	program.add_argument("--usb-ip")
		.help("Export USB over USB/IP on HOST:PORT (default: a free loopback port)")
		.default_value("127.0.0.1:0")
		.nargs(argparse::nargs_pattern::optional);

	program.add_argument("--no-usb-auto-attach")
		.help("Disable automatic local USB/IP attachment on Linux")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("--usartd")
		.help("Connect to usartd.pl in QEMU")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("-W", "--wait-for-serial")
		.help("Wait for first byte on serial port")
		.default_value(false)
		.implicit_value(true);

	program.add_group("Trace options");

	program.add_argument("--gdb")
		.help("Run firmware with GDB")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("-D", "--trace")
		.help("Debug channels for logs and register accesses, for example '*,-DSP.*' or 'USART0,LCD0'")
		.nargs(1);

	program.add_argument("--trace-io")
		.help("Debug channels for register accesses only")
		.nargs(1);

	program.add_argument("--trace-log")
		.help("Debug channels for logs only")
		.nargs(1);

	program.add_argument("--trace-time")
		.help("Prefix debug lines with the emulated time")
		.default_value(false)
		.implicit_value(true);

	program.add_group("QEMU options");

	program.add_argument("--headless")
		.help("Run QEMU without a display")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("--qemu-monitor")
		.help("QEMU monitor")
		.nargs(1);

	program.add_argument("--memory-timing")
		.help("Model cache, memory and peripheral bus stalls")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("--no-quirks")
		.help("Disable board quirks that hide firmware races on the faster emulated CPU")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("--qemu-accel")
		.help("QEMU -accel options (default: tcg,vcpu-timers=on,cross-page-links=on, or tcg with --qemu-icount)")
		.nargs(1);

	program.add_argument("--qemu-icount")
		.help("QEMU -icount options, for example shift=3,sleep=off")
		.nargs(1);

	program.add_argument("--qemu-run-with-gdb")
		.help("Run emulator using GDB (debug)")
		.default_value(false)
		.implicit_value(true);

	program.add_argument("-E", "--qemu-stop-on-exception")
		.help("Stop QEMU on ARM exception")
		.default_value(false)
		.implicit_value(true);

	bool dryRun = false;
	program.add_argument("--dry-run")
		.help("Print the QEMU command without starting QEMU")
		.store_into(dryRun);

	program.add_argument("--qemu-debug")
		.help("QEMU -d log items added to cpu_reset,cpu_exit,guest_errors,unimp, for example 'int'")
		.nargs(1);

	std::vector<std::string> launcherArgs(argv, argv + argc);
	std::vector<std::string> extraQemuArgs;
	auto separator = std::find(launcherArgs.begin(), launcherArgs.end(), "--");
	if (separator != launcherArgs.end()) {
		extraQemuArgs.assign(separator + 1, launcherArgs.end());
		launcherArgs.erase(separator, launcherArgs.end());
	}

	try {
		program.parse_args(launcherArgs);
	} catch (const std::exception &err) {
		spdlog::error("{}", err.what());
		std::cerr << program;
		std::exit(1);
	}

	std::vector<std::string> qemuArgs;
	std::string qemuBin;
	try {
		qemuBin = getQemuBinaryPath();
	} catch (const std::exception &error) {
		spdlog::error("{}", error.what());
		return 1;
	}

	auto device = program.get<std::string>("--device");
	auto siemensEsn = program.get<std::string>("--siemens-esn");
	auto siemensImei = program.get<std::string>("--siemens-imei");
	auto fullflash = program.get<std::string>("--fullflash");
	SimOptions sim = {
		.source = program.get<std::string>("--sim"),
		.readerName = program.get<std::string>("--sim-reader-name"),
		.imsi = program.get<std::string>("--sim-imsi"),
		.operatorCode = program.get<std::string>("--sim-operator"),
		.ki = program.get<std::string>("--sim-ki"),
		.pin1 = program.get<std::string>("--sim-pin1"),
		.pin2 = program.get<std::string>("--sim-pin2"),
		.puk1 = program.get<std::string>("--sim-puk1"),
		.puk2 = program.get<std::string>("--sim-puk2"),
		.storage = program.get<std::string>("--sim-storage"),
	};
	auto startup = program.get<std::string>("--startup");
	bool rw = program.get<bool>("--rw");

	if (sim.source != "virtual" && sim.source != "none" && sim.source != "reader") {
		spdlog::error("--sim must be virtual, none, or reader");
		return 1;
	}

	if (!sim.readerName.empty() && sim.source != "reader") {
		spdlog::error("--sim-reader-name can only be used with --sim reader");
		return 1;
	}

	bool hasVirtualSimOptions = !sim.ki.empty() || !sim.pin1.empty() || !sim.pin2.empty() ||
		!sim.puk1.empty() || !sim.puk2.empty() || !sim.storage.empty();
	if (hasVirtualSimOptions && sim.source != "virtual") {
		spdlog::error("--sim-ki, --sim-pin*, --sim-puk* and --sim-storage can only be used with --sim virtual");
		return 1;
	}
	if (!sim.storage.empty())
		sim.storage = std::filesystem::absolute(sim.storage).string();

	if (startup.empty()) {
		spdlog::error("--startup must not be empty");
		return 1;
	}

	if (device.empty() && fullflash.empty()) {
		spdlog::error("Specify --device or --fullflash");
		return 1;
	}

	std::string boardConfig;
	std::string platform;
	try {
		device = resolveDeviceAlias(device.empty() ? detectDevice(fullflash) : device);
		boardConfig = getBoardConfigPath(device);
		platform = getBoardPlatform(boardConfig);
	} catch (const std::exception &error) {
		spdlog::error("{}", error.what());
		return 1;
	}

	FlashOptions flash0 = {
		.otp0 = program.get<std::string>("--flash-otp0"),
		.otp1 = program.get<std::string>("--flash-otp1"),
		.otp0File = program.get<std::string>("--flash-otp0-file"),
		.otp1File = program.get<std::string>("--flash-otp1-file"),
		.efaFile = program.get<std::string>("--flash-efa-file"),
	};
	bool hasOTP = !flash0.otp0.empty() || !flash0.otp1.empty() || !flash0.otp0File.empty() ||
		!flash0.otp1File.empty() || !flash0.efaFile.empty();

	if (program.is_used("--siemens-esn") || program.is_used("--siemens-imei")) {
		try {
			if (!siemensEsn.empty())
				flash0.otp0 = SiemensFW::esnToOtp(siemensEsn);
			if (!siemensImei.empty())
				flash0.otp1 = SiemensFW::imeiToOtp(siemensImei);
		} catch (const std::invalid_argument &error) {
			spdlog::error("{}", error.what());
			return 1;
		}
		hasOTP = true;
	}

	if (platform == "siemens" && !hasOTP) {
		flash0.otp0 = SiemensFW::esnToOtp(DEFAULT_ESN);
		flash0.otp1 = SiemensFW::imeiToOtp(DEFAULT_IMEI);

		if (program.get<bool>("--siemens-recalc")) {
			try {
				std::vector<uint8_t> data;
				if (!readFile(fullflash, data))
					throw std::runtime_error("Can't read fullflash: " + fullflash);

				SiemensFW::Keys keys;
				keys.imei = DEFAULT_IMEI;
				keys.esn = (uint32_t) std::stoul(DEFAULT_ESN, nullptr, 16);
				keys.skey = 12345678;
				keys.masterKeys.fill(12345678);
				auto result = SiemensFW::recalculateFullflash(data, keys);
				if (result && result->changed) {
					if (rw) {
						if (!replaceFile(fullflash, data))
							throw std::runtime_error("Can't replace fullflash: " + fullflash);
					} else {
						fullflash = fullflashCopy.create(data);
					}
				}
			} catch (const std::exception &err) {
				spdlog::error("{}", err.what());
				return 1;
			}
		} else if (!fullflash.empty()) {
			try {
				if (auto otp = SiemensFW::recoverOtp(fullflash)) {
					flash0.otp0 = otp->otp0;
					flash0.otp1 = otp->otp1;
				}
			} catch (const std::exception &err) {
				spdlog::warn("{}", err.what());
			}
		}
	}

	if (program.get<bool>("--qemu-run-with-gdb")) {
		qemuArgs.emplace_back("gdb");
		qemuArgs.emplace_back("--args");
	}

	qemuArgs.emplace_back(qemuBin);

	auto clockArguments = getQemuClockArguments(program.present("--qemu-accel"), program.present("--qemu-icount"));
	qemuArgs.insert(qemuArgs.end(), clockArguments.begin(), clockArguments.end());

	std::string machine = "generic-board,board=" + boardConfig + ",startup=" + startup;
	if (program.get<bool>("--qemu-stop-on-exception"))
		machine += ",stop-on-exception=on";
	if (program.get<bool>("--wait-for-serial"))
		machine += ",wait-for-serial=on";
	if (program.get<bool>("--memory-timing"))
		machine += ",memory-timing=on";
	bool builtinCell = !program.is_used("--gsm-osmotrx") && !program.is_used("--gsm-trxmux") &&
		!program.get<bool>("--gsm-off");
	bool cellOptions = program.is_used("--gsm-arfcn") || program.get<bool>("--gsm-pcs1900") ||
		program.is_used("--gsm-gsmtap") || program.is_used("--gsm-attach-reject") ||
		program.is_used("--gsm-access-reject") || program.is_used("--gsm-ccch-timeslots");
	if (cellOptions && !builtinCell) {
		spdlog::error("--gsm-arfcn, --gsm-pcs1900, --gsm-gsmtap, --gsm-*-reject and --gsm-ccch-timeslots need the "
			"built-in cell");
		return 1;
	}
	bool trxmux = program.is_used("--gsm-trxmux");
	if (program.is_used("--gsm-trxmux-cells") && !trxmux) {
		spdlog::error("--gsm-trxmux-cells applies only to --gsm-trxmux");
		return 1;
	}
	auto roamingCells = program.get<std::vector<std::string>>("--gsm-roaming");
	if (!roamingCells.empty() && program.get<bool>("--gsm-off")) {
		spdlog::error("--gsm-roaming needs a network");
		return 1;
	}
	std::vector<std::string> gsmNetworks;
	std::vector<unsigned long> takenArfcns;
	auto endpoint = program.present(trxmux ? "--gsm-trxmux" : "--gsm-osmotrx");
	if (endpoint) {
		size_t colon = endpoint->rfind(':');
		if (colon == std::string::npos) {
			spdlog::error("--gsm-osmotrx and --gsm-trxmux expect HOST:PORT");
			return 1;
		}
		std::string portProperty = trxmux ? "mux-port" : "base-port";
		unsigned cells = trxmux ? program.present<unsigned>("--gsm-trxmux-cells").value_or(1) : 1;
		if (cells < 1 || cells > GSM_CELLS_MAX) {
			spdlog::error("--gsm-trxmux-cells expects 1 to {}", GSM_CELLS_MAX);
			return 1;
		}
		for (unsigned i = 0; i < cells; i++) {
			std::string id = "gsm" + std::to_string(gsmNetworks.size());
			qemuArgs.emplace_back("-object");
			qemuArgs.emplace_back("gsm-osmotrx,id=" + id + ",address=" + endpoint->substr(0, colon) + "," +
				portProperty + "=" + endpoint->substr(colon + 1));
			gsmNetworks.push_back(id);
		}
	} else if (!program.get<bool>("--gsm-off")) {
		qemuArgs.emplace_back("-netdev");
		qemuArgs.emplace_back("user,id=gsm-net");
		std::string cell = "gsm-bts,id=gsm0,netdev=gsm-net";
		std::string arfcn = program.present("--gsm-arfcn").value_or(GSM_BUILTIN_ARFCN);
		cell += ",arfcn=" + arfcn;
		if (program.get<bool>("--gsm-pcs1900")) {
			cell += ",pcs1900=on";
		} else if (isDigits(arfcn) && arfcn.size() <= GSM_ARFCN_DIGITS_MAX) {
			takenArfcns.push_back(std::stoul(arfcn));
		}
		if (auto gsmtap = program.present("--gsm-gsmtap"))
			cell += ",gsmtap=" + *gsmtap;
		if (auto cause = program.present<unsigned>("--gsm-attach-reject"))
			cell += ",attach-reject-cause=" + std::to_string(*cause);
		if (auto count = program.present<unsigned>("--gsm-access-reject"))
			cell += ",access-reject-count=" + std::to_string(*count);
		if (auto timeslots = program.present<unsigned>("--gsm-ccch-timeslots"))
			cell += ",ccch-timeslots=" + std::to_string(*timeslots);
		qemuArgs.emplace_back("-object");
		qemuArgs.emplace_back(cell);
		gsmNetworks.push_back("gsm0");
	}
	for (const auto &roaming : roamingCells) {
		size_t colon = roaming.find(':');
		std::string plmn = roaming.substr(0, colon);
		std::string arfcn = colon == std::string::npos ? GSM_ROAMING_ARFCN : roaming.substr(colon + 1);
		bool isPlmnValid = (plmn.size() == 5 || plmn.size() == 6) && isDigits(plmn);
		if (!isPlmnValid || !isDigits(arfcn) || arfcn.size() > GSM_ARFCN_DIGITS_MAX) {
			spdlog::error("--gsm-roaming expects PLMN[:ARFCN], with a PLMN of 5 or 6 digits");
			return 1;
		}
		unsigned long channel = std::stoul(arfcn);
		if (std::find(takenArfcns.begin(), takenArfcns.end(), channel) != takenArfcns.end()) {
			spdlog::error("--gsm-roaming: ARFCN {} is taken, give each cell its own", channel);
			return 1;
		}
		takenArfcns.push_back(channel);
		std::string id = "gsm" + std::to_string(gsmNetworks.size());
		qemuArgs.emplace_back("-object");
		qemuArgs.emplace_back("gsm-bts,id=" + id + ",arfcn=" + arfcn + ",plmn=" + plmn + ",lu-reject-cause=11");
		gsmNetworks.push_back(id);
	}
	if (gsmNetworks.size() > GSM_CELLS_MAX) {
		spdlog::error("At most {} GSM cells: --gsm-trxmux-cells and --gsm-roaming together", GSM_CELLS_MAX);
		return 1;
	}
	if (gsmNetworks.size() == 1) {
		machine += ",gsm-network=" + gsmNetworks[0];
	} else if (gsmNetworks.size() > 1) {
		std::string cells = "gsm-cells,id=gsm-air";
		for (size_t i = 0; i < gsmNetworks.size(); i++)
			cells += ",network" + std::to_string(i) + "=" + gsmNetworks[i];
		qemuArgs.emplace_back("-object");
		qemuArgs.emplace_back(cells);
		machine += ",gsm-network=gsm-air";
	}

	if (program.get<bool>("--no-quirks"))
		machine += ",quirks=off";
	if (!fullflash.empty()) {
		machine += ",fullflash=fullflash";
		if (flash0.otp0File.empty())
			flash0.otp0File = fullflash + ".cfi-otp0";
		if (flash0.otp1File.empty())
			flash0.otp1File = fullflash + ".cfi-otp1";
		if (flash0.efaFile.empty())
			flash0.efaFile = fullflash + ".cfi-efa";
	}
	const std::pair<std::string, std::string> flashProperties[] = {
		{ "flash-otp0", flash0.otp0 },
		{ "flash-otp1", flash0.otp1 },
		{ "flash-otp0-file", flash0.otp0File },
		{ "flash-otp1-file", flash0.otp1File },
		{ "flash-efa-file", flash0.efaFile },
	};
	for (const auto &[name, value] : flashProperties) {
		if (!value.empty())
			machine += "," + name + "=" + value;
	}
	qemuArgs.emplace_back("-machine");
	qemuArgs.emplace_back(machine);

	if (program.get<bool>("--headless")) {
		qemuArgs.emplace_back("-display");
		qemuArgs.emplace_back("none");
	}

	if (!fullflash.empty()) {
		if (rw)
			spdlog::warn("Write mode enabled! Your fullflash will be modified!");
		qemuArgs.emplace_back("-blockdev");
		qemuArgs.emplace_back("driver=raw,node-name=fullflash,file.driver=file,file.filename=" + fullflash +
			(rw ? "" : ",read-only=on"));
	}


	if (program.present("--sdcard-state") && !program.present("--sdcard")) {
		spdlog::error("--sdcard-state can only be used with --sdcard");
		return 1;
	}
	if (auto sdcard = program.present("--sdcard")) {
		std::string file = *sdcard;
		if (std::filesystem::is_directory(file))
			file = "fat:rw:16:" + file;
		qemuArgs.emplace_back("-drive");
		qemuArgs.emplace_back("if=sd,index=0,format=raw,file=" + file);
		if (auto type = program.present("--sdcard-type")) {
			qemuArgs.emplace_back("-global");
			qemuArgs.emplace_back("sd-slot.card-type=" + *type);
		}
		if (auto state = program.present("--sdcard-state")) {
			qemuArgs.emplace_back("-global");
			qemuArgs.emplace_back("sd-slot.state-file=" + std::filesystem::absolute(*state).string());
		}
	}

	std::vector<std::string> debugChannels;
	if (program.present("--trace")) {
		std::string channels = program.get<std::string>("--trace");
		debugChannels.emplace_back("log=" + channels);
		debugChannels.emplace_back("io=" + channels);
	}
	if (program.present("--trace-io"))
		debugChannels.emplace_back("io=" + program.get<std::string>("--trace-io"));
	if (program.present("--trace-log"))
		debugChannels.emplace_back("log=" + program.get<std::string>("--trace-log"));
	if (program.get<bool>("--trace-time"))
		debugChannels.emplace_back("time=on");
	if (!debugChannels.empty()) {
		qemuArgs.emplace_back("-debug-channels");
		qemuArgs.emplace_back(joinStrings(debugChannels, ","));
	}

	if (program.present("--accessory")) {
		qemuArgs.emplace_back("-global");
		qemuArgs.emplace_back("accessory-connector.accessory=" + program.get<std::string>("--accessory"));
	}

	if (auto camera = program.present("--camera")) {
		try {
			auto cameraArgs = getQemuCameraArguments(*camera);
			qemuArgs.insert(qemuArgs.end(), cameraArgs.begin(), cameraArgs.end());
		} catch (const std::exception &error) {
			spdlog::error("{}", error.what());
			return 1;
		}
	}

	auto simDevice = getSimDevice(sim);
	if (!simDevice.empty()) {
		qemuArgs.emplace_back("-device");
		qemuArgs.emplace_back(simDevice);
	}

	if (program.get<bool>("--gdb")) {
		qemuArgs.emplace_back("-s");
		qemuArgs.emplace_back("-S");
	}

	try {
		std::optional<std::string> usbIp;
		if (program.is_used("--usb-ip"))
			usbIp = program.get<std::string>("--usb-ip");
#ifdef __linux__
		bool usbAutoAttach = !program.get<bool>("--no-usb-auto-attach");
#else
		bool usbAutoAttach = false;
#endif
		auto serial = getQemuSerialArguments(
			program.get<std::vector<std::string>>("--serial"), program.get<bool>("--usartd"),
			usbIp, usbAutoAttach
		);
		qemuArgs.insert(qemuArgs.end(), serial.begin(), serial.end());

#ifdef __linux__
		bt.hci = program.present("--bt-hci");
#endif
		bt.lan = program.present("--bt-lan");
		bt.socket = program.present("--bt-socket");
		bt.rootcanal = program.present("--bt-rootcanal");
		bt.usbIp = program.present("--bt-usb-ip");
		bt.usbAutoAttach = usbAutoAttach;
		auto bluetooth = getQemuBluetoothArguments(bt);
		qemuArgs.insert(qemuArgs.end(), bluetooth.begin(), bluetooth.end());
	} catch (const std::exception &error) {
		spdlog::error("{}", error.what());
		return 1;
	}

	if (program.present("--qemu-monitor")) {
		qemuArgs.emplace_back("-monitor");
		qemuArgs.emplace_back(program.get<std::string>("--qemu-monitor"));
	}

	std::string qemuDebug = "cpu_reset,cpu_exit,guest_errors,unimp";
	if (program.present("--qemu-debug"))
		qemuDebug += "," + program.get<std::string>("--qemu-debug");
	qemuArgs.emplace_back("-d");
	qemuArgs.emplace_back(qemuDebug);

	qemuArgs.insert(qemuArgs.end(), extraQemuArgs.begin(), extraQemuArgs.end());

#if !defined(_WIN32) && !defined(__APPLE__)
	setEnvironmentVariable("GTK_MODULES", "");
	setEnvironmentVariable("GTK2_MODULES", "");
	setEnvironmentVariable("GTK3_MODULES", "");
#endif

	spdlog::info("---------------------------------------------------");
	spdlog::info("{}", joinStrings(qemuArgs, " "));
	spdlog::info("---------------------------------------------------");

	if (dryRun)
		return 0;

	try {
		return executeProcess(qemuArgs);
	} catch (const std::exception &error) {
		spdlog::error("{}", error.what());
		return 1;
	}
}

static void appendQemuOption(std::string &device, const char *name, const std::string &value) {
	if (!value.empty())
		device += std::string(",") + name + "=" + escapeQemuOptionValue(value);
}

static std::string getSimDevice(const SimOptions &sim) {
	if (sim.source == "virtual") {
		std::string device = "gsm-sim,id=SIM_CARD";
		appendQemuOption(device, "operator", sim.operatorCode);
		appendQemuOption(device, "imsi", sim.imsi);
		appendQemuOption(device, "ki", sim.ki);
		appendQemuOption(device, "pin1", sim.pin1);
		if (!sim.pin1.empty())
			device += ",pin1-enabled=on";
		appendQemuOption(device, "pin2", sim.pin2);
		appendQemuOption(device, "puk1", sim.puk1);
		appendQemuOption(device, "puk2", sim.puk2);
		appendQemuOption(device, "storage", sim.storage);
		return device;
	}
	if (sim.source == "reader") {
		std::string device = "iso7816-host-card";
		appendQemuOption(device, "reader", sim.readerName);
		return device;
	}
	return "";
}

static std::string detectDevice(const std::string &fullflash) {
	if (auto info = SiemensFW::probeFullflash(fullflash)) {
		spdlog::info("Detected device: {} ({} {})", info->device, info->vendor, info->model);
		return info->device;
	}

	std::vector<uint8_t> data;
	if (!readFile(fullflash, data))
		throw std::runtime_error("Can't read fullflash: " + fullflash);

	auto boards = detectBoards(getBoardDirectory(), data);
	if (boards.empty())
		throw std::runtime_error("Can't detect device from fullflash, specify --device");
	if (boards.size() > 1) {
		std::vector<std::string> devices;
		for (const auto &board : boards)
			devices.push_back(board.device);
		throw std::runtime_error("Fullflash matches several devices (" + joinStrings(devices, ", ") + "), specify --device");
	}

	spdlog::info("Detected device: {} ({} {})", boards[0].device, boards[0].vendor, boards[0].model);
	return boards[0].device;
}

static std::vector<std::filesystem::path> getBoardDirectories() {
	auto exeDir = getExecutableDirectory();
	return {
		exeDir / "../hwdb/board", // build
		exeDir / "../share/pmb887x-emu/boards", // installed
		exeDir / "boards", // portable version
	};
}

static std::filesystem::path getBoardDirectory() {
	for (const auto &dir : getBoardDirectories()) {
		std::error_code ec;
		if (std::filesystem::is_directory(dir, ec))
			return std::filesystem::canonical(dir);
	}
	throw std::runtime_error("Board configuration directory not found");
}

static std::optional<std::filesystem::path> findBoardConfigPath(const std::string &device) {
	for (const auto &dir : getBoardDirectories()) {
		auto path = dir / (device + ".toml");
		std::error_code ec;
		if (std::filesystem::exists(path, ec))
			return std::filesystem::canonical(path);
	}
	return std::nullopt;
}

static std::string resolveDeviceAlias(const std::string &device) {
	if (device.ends_with(".toml") || device.ends_with(".TOML") || findBoardConfigPath(device))
		return device;

	auto board = findBoardByAlias(getBoardDirectory(), device);
	if (!board)
		return device;

	spdlog::info("Device alias {} is {}", device, *board);
	return *board;
}

static std::string getBoardConfigPath(const std::string &device) {
	if (device.ends_with(".toml") || device.ends_with(".TOML"))
		return device;

	auto path = findBoardConfigPath(device);
	if (!path)
		throw std::runtime_error("QEMU configuration file not found: " + device);
	return path->string();
}

static std::string getQemuBinaryPath() {
	auto exeDir = getExecutableDirectory();

	std::vector<std::filesystem::path> variants;
	if (isWindows()) {
		variants = {
			exeDir / "qemu-build/qemu-system-arm.exe", // build
			exeDir / "qemu/qemu-system-arm.exe", // portable version
		};
	} else {
		variants = {
			exeDir / "qemu-install/bin/qemu-system-arm", // build
			exeDir / "../share/pmb887x-emu/qemu/bin/qemu-system-arm", // installed
			exeDir / "qemu/bin/qemu-system-arm", // portable version
		};
	}

	for (const auto &path : variants) {
		std::error_code ec;
		if (std::filesystem::exists(path, ec))
			return std::filesystem::canonical(path).string();
	}

	throw std::runtime_error("QEMU binary not found!");
}
