#!/usr/bin/env python3

import argparse
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import tty


ROOT = Path(__file__).resolve().parent.parent
UNIT_ROOT = ROOT / "bsp" / "unit"
LOCK_PATH = ROOT / "build" / "unit-tests.lock"
LOCK_HELD_ENV = "PMB887X_UNIT_LOCK_HELD"
AUDIO_EXPECT_PREFIX = b"# AUDIO-EXPECT: "
AUDIO_CAPTURE_RATE_HZ = 48000
FIRMWARE_START_S = 5
USB_SERIAL_SETTLE_S = 3
BSP_ROOT = ROOT / "bsp"
E2E_ROOT = BSP_ROOT / "e2e"
E2E_RUNNERS = {
    ".ts": [E2E_ROOT / "node_modules" / ".bin" / "tsx"],
    ".py": [sys.executable, "-u"],
}


LAUNCHER_LOG_PREFIX = re.compile(r"^\[[^]]*\] \[[a-z]+\] ")


def read_launcher_qemu_command(launcher_command):
    launcher = subprocess.Popen(
        ["stdbuf", "-oL", *launcher_command], cwd=ROOT, start_new_session=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    env = {}
    qemu_command = None
    separators = 0
    for line in launcher.stdout:
        message = LAUNCHER_LOG_PREFIX.sub("", line.rstrip("\n"))
        if message.startswith("-----"):
            separators += 1
            if separators == 2:
                break
        elif separators == 1 and message.startswith("export "):
            name, value = message.removeprefix("export ").split("=", 1)
            env[name] = value
        elif separators == 1:
            qemu_command = message.split(" ")
    stop(launcher)

    if qemu_command is None:
        sys.exit("Cannot read the QEMU command line from: " + " ".join(map(str, launcher_command)))
    return env, qemu_command


def wasm_emulator_command(launcher_command, qemu_js):
    launcher_command = list(launcher_command)
    if "--headless" not in launcher_command:
        separator = launcher_command.index("--") if "--" in launcher_command else len(launcher_command)
        launcher_command.insert(separator, "--headless")
    env, qemu_command = read_launcher_qemu_command(launcher_command)

    qemu_args = qemu_command[1:]
    for i, arg in enumerate(qemu_args[:-1]):
        if arg == "-serial" and qemu_args[i + 1].startswith("/dev/"):
            qemu_args[i + 1] = "pipe:" + qemu_args[i + 1]
    return ["node", ROOT / "tools" / "qemu_wasm.mjs", qemu_js, *qemu_args], {**os.environ, **env}


def terminate(signum, _frame):
    raise SystemExit(128 + signum)


def stop(process):
    if process is None:
        return
    if process.poll() is not None:
        return

    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def bridge(source, target):
    try:
        while data := os.read(source, 4096):
            while data:
                written = os.write(target, data)
                data = data[written:]
    except OSError:
        pass


class SerialPair:
    def __init__(self, descriptors):
        self.qemu_master, qemu_slave = pty.openpty()
        self.test_master, test_slave = pty.openpty()
        descriptors.extend((self.qemu_master, qemu_slave, self.test_master, test_slave))
        tty.setraw(qemu_slave)
        tty.setraw(test_slave)
        self.qemu_path = os.ttyname(qemu_slave)
        self.test_path = os.ttyname(test_slave)

    def start(self):
        threading.Thread(target=bridge, args=(self.qemu_master, self.test_master), daemon=True).start()
        threading.Thread(target=bridge, args=(self.test_master, self.qemu_master), daemon=True).start()


def usbip_remote(address):
    host, _, port = address.rpartition(":")
    if host in ("", "0.0.0.0"):
        host = "127.0.0.1"
    elif host == "[::]":
        host = "::1"
    else:
        host = host.removeprefix("[").removesuffix("]")
    return f"{host}:{port}"


def usb_serial_path(address):
    remote = usbip_remote(address)
    ports = subprocess.run(["usbip", "port"], capture_output=True, text=True)
    if ports.returncode != 0:
        raise RuntimeError(ports.stderr.strip() or "usbip port failed")
    for line in ports.stdout.splitlines():
        if f"usbip://{remote}/1-1" not in line.split():
            continue
        bus_id = line.split()[0]
        matches = []
        for tty_path in Path("/sys/class/tty").glob("tty*"):
            device = tty_path.resolve()
            if bus_id not in device.parts or "vhci_hcd" not in str(device):
                continue
            for parent in device.parents:
                interface = parent / "bInterfaceNumber"
                try:
                    number = int(interface.read_text(), 16)
                except FileNotFoundError:
                    continue
                matches.append((number, tty_path.name))
                break
        if matches:
            return "/dev/" + max(matches)[1]
    return None


def check_emulator(emulator):
    status = emulator.poll()
    if status is not None:
        raise RuntimeError(f"QEMU exited with status {status} before the test finished")


def wait_usb_serial(emulator, get_port, deadline, connected, settle_s=0, test=None):
    previous = None
    since = time.monotonic()
    while True:
        check_emulator(emulator)
        if test is not None and test.poll() is not None:
            raise RuntimeError(f"Test exited with status {test.returncode} before USB serial was ready")
        if time.monotonic() >= deadline:
            state = "appear" if connected else "disappear"
            raise TimeoutError(f"USB serial port did not {state}")
        path = get_port()
        if path != previous:
            previous = path
            since = time.monotonic()
        if bool(path) == connected and time.monotonic() - since >= settle_s:
            return path
        time.sleep(0.1)


class UsbMonitor:
    def __init__(self, path, emulator, deadline):
        with socket.socket(socket.AF_UNIX) as channel:
            channel.settimeout(3)
            while True:
                check_emulator(emulator)
                try:
                    channel.connect(str(path))
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    if time.monotonic() >= deadline:
                        raise TimeoutError("QMP socket did not appear")
                    time.sleep(0.05)
            self.stream = channel.makefile("rwb")
        try:
            if "QMP" not in json.loads(self.stream.readline()):
                raise RuntimeError("expected QMP greeting")
            self.execute("qmp_capabilities")
        except Exception:
            self.stream.close()
            raise

    def execute(self, command, **arguments):
        self.stream.write(json.dumps({"execute": command, "arguments": arguments}).encode() + b"\n")
        self.stream.flush()
        while True:
            reply = json.loads(self.stream.readline())
            if "error" in reply:
                raise RuntimeError(reply["error"]["desc"])
            if "return" in reply:
                return reply["return"]

    def set_cable(self, connected):
        self.execute("qom-set", path="/machine/peripheral/IO_CONNECTOR", property="accessory",
                     value="usb-cable" if connected else "none")

    def connect_cable(self):
        if not self.execute("qom-get", path="/machine/peripheral/USB_PORT", property="port.device"):
            self.set_cable(True)

    def serial_ready(self):
        return any(port["label"] == "usb-serial" and port["frontend-open"]
                   for port in self.execute("query-chardev"))


def forward_test_output(source, result):
    pending = b""
    while data := source.read(4096):
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()
        lines = (pending + data).split(b"\n")
        pending = lines.pop()
        for line in lines:
            if line.startswith(b"not ok "):
                result["failed"] = True
            if line.startswith(b"# result: "):
                result["passed"] = b"PASS" in line and b"(0 failed)" in line
            if line.startswith(AUDIO_EXPECT_PREFIX):
                result["audio_expect"].append(line[len(AUDIO_EXPECT_PREFIX):].decode().strip())


def forward_e2e_output(source):
    for line in source:
        sys.stdout.buffer.write(b"# " + line.rstrip(b"\n") + b"\n")
        sys.stdout.buffer.flush()


def print_e2e_result(unit, passed):
    if passed:
        print(f"ok 1 - {unit}\n1..1\n# result: PASS (0 failed)", flush=True)
    else:
        print(f"not ok 1 - {unit}\n1..1\n# result: FAIL (1 failed)", flush=True)


def wait_for_test(test, emulator, timeout, deadline, connected=None):
    while True:
        test_status = test.poll()
        if test_status is not None:
            return test_status
        check_emulator(emulator)
        if connected and not connected():
            print("USB serial port disconnected during the test", file=sys.stderr)
            return 1

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            print(f"timeout after {timeout} seconds", file=sys.stderr)
            return 124
        time.sleep(min(0.1, remaining))


def check_audio(audio_path, expectations):
    import audio_check

    if not expectations:
        print("not ok - audio capture requested, but the test printed no AUDIO-EXPECT lines")
        return False
    if not audio_path.is_file():
        print(f"not ok - QEMU wrote no audio to {audio_path}")
        return False

    passed, messages = audio_check.check_recording(audio_path, expectations)
    for message in messages:
        print(f"# audio: {message}")
    if not passed:
        print(f"not ok - recorded audio matches AUDIO-EXPECT, kept {audio_path}")
    return passed


def acquire_run_lock():
    LOCK_PATH.parent.mkdir(parents=True, exist_ok=True)
    lock = open(LOCK_PATH, "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        lock.close()
        print("error: another unit.py or unit-all.py run is in progress", file=sys.stderr)
        return None
    return lock


def unit_build_dir(unit_root, device):
    return unit_root / "build" / device


def build_units(unit_root, device, units, jobs=None):
    build_dir = unit_build_dir(unit_root, device)
    configure_command = [
        "cmake", "-B", build_dir,
        f"-DBOARD={device}",
        "-DBOOT=extram",
        "-DTEST_COLOR=ON",
    ]
    build_command = ["cmake", "--build", build_dir, "--target", *units]
    if jobs is not None:
        build_command.extend(["--parallel", str(jobs)])
    if subprocess.run(configure_command, cwd=unit_root).returncode != 0:
        return False
    return subprocess.run(build_command, cwd=unit_root).returncode == 0


def split_test_name(test):
    kind, _, name = test.rpartition("/")
    return kind or "unit", name


def find_e2e_test(name):
    for suffix in E2E_RUNNERS:
        path = E2E_ROOT / name / (name + suffix)
        if path.is_file():
            return path
    return None


def install_typescript_dependencies():
    install_marker = BSP_ROOT / "node_modules" / ".modules.yaml"
    lockfile = BSP_ROOT / "pnpm-lock.yaml"
    if install_marker.is_file() and lockfile.stat().st_mtime_ns <= install_marker.stat().st_mtime_ns:
        return True
    command = ["pnpm", "--dir", BSP_ROOT, "install", "--frozen-lockfile", "--prefer-offline"]
    if subprocess.run(command, cwd=ROOT).returncode != 0:
        return False
    install_marker.touch()
    return True


def main():
    signal.signal(signal.SIGTERM, terminate)

    parser = argparse.ArgumentParser(
        usage="%(prog)s -d DEVICE [-f FULLFLASH] -u UNIT [-t SECONDS] [--unit-root DIR] [--no-build] [--no-bsp-build] [-- EMU_ARG ...]",
        description="Build QEMU and run one BSP unit test or e2e test",
        epilog=(
            "examples:\n"
            "  unit.py -d siemens-el71 -f EL71.bin -u stm -- --trace STM\n"
            "  unit.py -d siemens-el71 -f EL71.bin -u e2e/gsm-ppp -- --gsm-trxmux 127.0.0.1:5750"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("-d", "--device", required=True, help="device slug, for example siemens-el71")
    parser.add_argument("-f", "--fullflash", type=Path, help="fullflash image")
    parser.add_argument("-u", "--unit", required=True, help="[unit/]NAME for a BSP unit test, e2e/NAME for an e2e test")
    parser.add_argument("-t", "--timeout", type=int, default=120, help="test timeout in seconds (default: 120)")
    parser.add_argument("--no-build", action="store_true", help="do not build QEMU")
    parser.add_argument("--usb-virtual", action="store_true", help="use the virtual host for e2e/usb-serial")
    parser.add_argument("--unit-root", type=Path, default=UNIT_ROOT, help="directory with the ARM test CMake project")
    parser.add_argument("--no-bsp-build", action="store_true", help="do not build the BSP unit test")
    parser.add_argument(
        "--audio-capture", action="store_true", help="record QEMU audio and check it against AUDIO-EXPECT lines"
    )
    parser.add_argument(
        "--wasm", type=Path, metavar="QEMU_JS",
        help="run QEMU from its WebAssembly build (qemu-system-arm.js) in node"
    )
    parser.add_argument(
        "emulator_args", nargs=argparse.REMAINDER, metavar="EMU_ARG", help="arguments after -- passed to QEMU"
    )
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    emulator_args = args.emulator_args[1:] if args.emulator_args[:1] == ["--"] else args.emulator_args

    kind, test_name = split_test_name(args.unit)
    if kind not in ("unit", "e2e"):
        parser.error(f"unknown test kind {kind!r}; use unit/NAME or e2e/NAME")
    e2e_test = None
    if kind == "e2e":
        e2e_test = find_e2e_test(test_name)
        if e2e_test is None:
            parser.error(f"e2e test not found: {E2E_ROOT / test_name / test_name}.ts or .py")
        if args.audio_capture:
            parser.error("--audio-capture is valid only for BSP unit tests")
        if args.fullflash is None:
            parser.error("e2e tests need --fullflash")

    if os.environ.get(LOCK_HELD_ENV) is None:
        run_lock = acquire_run_lock()
        if run_lock is None:
            return 2

    for index, option in enumerate(emulator_args):
        if option == "--":
            break
        if option.startswith(("--usb-ip=", "--accessory=")):
            emulator_args[index:index + 1] = option.split("=", 1)
    usb_e2e = kind == "e2e" and test_name == "usb-serial"
    usb_cdc = kind == "unit" and test_name == "usb-cdc-acm"
    usb_test = kind == "unit" and test_name.startswith("usb-") and test_name not in ("usb-clock", "usb-cdc-acm")
    explicit_serial = any(option.split("=", 1)[0] == "--usb-serial" for option in emulator_args)
    if (usb_test or usb_e2e or usb_cdc) and explicit_serial:
        parser.error("USB tests manage their own serial endpoint")
    if args.usb_virtual and "--usb-ip" in emulator_args:
        parser.error("--usb-virtual conflicts with --usb-ip")
    if "--usb-ip" in emulator_args and emulator_args.index("--usb-ip") + 1 == len(emulator_args):
        parser.error("--usb-ip requires HOST:PORT")
    if usb_test and "--usb-auto-attach" in emulator_args:
        emulator_args.remove("--usb-auto-attach")

    if not args.no_build and not args.wasm and subprocess.run([ROOT / "tools" / "build.sh"], cwd=ROOT).returncode != 0:
        return 2

    unit_root = args.unit_root.resolve()
    build_dir = unit_build_dir(unit_root, args.device)
    if e2e_test is None and not args.no_bsp_build and not build_units(unit_root, args.device, [test_name]):
        return 2
    if (e2e_test is None or e2e_test.suffix == ".ts") and not install_typescript_dependencies():
        return 2

    descriptors = []
    uart = SerialPair(descriptors)
    uart.start()
    test_serial = uart.test_path
    emulator_command = [
        ROOT / "build" / "pmb887x-emu",
        "--device", args.device,
    ]
    if args.fullflash is not None:
        emulator_command.extend(["--fullflash", args.fullflash.expanduser()])
    emulator_command.extend(["--serial", uart.qemu_path])
    if e2e_test is None:
        emulator_command.append("-W")
    test_env = os.environ.copy()
    test_env.pop("PMB887X_USB_IP", None)
    test_env.pop("PMB887X_USB_SERIAL", None)
    test_env.pop("PMB887X_USB_TTY_LINK", None)
    auto_cable = (usb_e2e or usb_cdc or usb_test) and "--accessory" not in emulator_args
    if usb_e2e and auto_cable:
        emulator_command.extend(["--accessory", "none"])
    if usb_e2e:
        test_env["PMB887X_USB_MODEL"] = args.device.split("-", 1)[-1]
    system_cdc = usb_cdc and "--usb-ip" in emulator_args
    virtual_cdc = usb_cdc and not system_cdc
    system_usb = (usb_e2e and not args.usb_virtual) or system_cdc
    if usb_test or system_usb:
        if "--usb-ip" in emulator_args:
            address = emulator_args[emulator_args.index("--usb-ip") + 1]
        else:
            with socket.socket() as listener:
                listener.bind(("127.0.0.1", 0))
                address = f"127.0.0.1:{listener.getsockname()[1]}"
            emulator_command.extend(["--usb-ip", address])
        if usb_test:
            test_env["PMB887X_USB_IP"] = address
    elif usb_e2e or usb_cdc:
        usb_serial = SerialPair(descriptors)
        emulator_command.extend(["--usb-serial", usb_serial.qemu_path])
        if usb_e2e:
            usb_serial.start()
            test_serial = usb_serial.test_path
        else:
            test_env["PMB887X_USB_SERIAL"] = usb_serial.test_path
    if not usb_test and (system_usb or "--usb-ip" in emulator_args) and "--usb-auto-attach" not in emulator_args:
        emulator_command.append("--usb-auto-attach")
    emulator_command.extend(emulator_args)
    monitor = None
    usb_dir = None
    needs_monitor = auto_cable or usb_e2e or virtual_cdc
    if needs_monitor or system_cdc:
        usb_dir = tempfile.TemporaryDirectory(prefix="unit-usb-")
    if system_cdc:
        tty_link = Path(usb_dir.name) / "serial"
        test_env["PMB887X_USB_TTY_LINK"] = str(tty_link)
    if needs_monitor:
        monitor_path = Path(usb_dir.name) / "qmp"
        if "--" not in emulator_command:
            emulator_command.append("--")
        emulator_command.extend(["-qmp", f"unix:{monitor_path},server=on,wait=off"])
    audio_path = None
    if args.audio_capture:
        audio_path = Path(tempfile.mkdtemp(prefix="unit-audio-")) / "audio.wav"
        if "--" not in emulator_command:
            emulator_command.append("--")
        emulator_command.extend(["-audio", f"driver=wav,path={audio_path},out.frequency={AUDIO_CAPTURE_RATE_HZ}"])
    if e2e_test is None:
        test_command = [
            ROOT / "bsp" / "boot.sh",
            build_dir / (test_name + ".bin"),
            "--device", test_serial,
        ]
        test_cwd = unit_root
        test_stderr = None
    else:
        test_command = [*E2E_RUNNERS[e2e_test.suffix], e2e_test, test_serial]
        test_cwd = e2e_test.parent
        test_stderr = subprocess.STDOUT

    emulator = None
    test = None
    output_thread = None
    result = {"failed": False, "passed": False, "audio_expect": []}
    emulator_env = None
    if args.wasm:
        emulator_command, emulator_env = wasm_emulator_command(emulator_command, args.wasm.resolve())

    try:
        emulator = subprocess.Popen(emulator_command, cwd=ROOT, env=emulator_env, start_new_session=True)
        if e2e_test is not None:
            time.sleep(FIRMWARE_START_S)
        deadline = time.monotonic() + args.timeout
        if needs_monitor:
            monitor = UsbMonitor(monitor_path, emulator, deadline)
            if auto_cable:
                monitor.connect_cable()

        def get_port():
            if system_usb:
                return usb_serial_path(address)
            return usb_serial.test_path if monitor.serial_ready() else None

        for attempt in range(2 if usb_e2e else 1):
            connected = None
            if usb_e2e:
                port = wait_usb_serial(emulator, get_port, deadline, True, USB_SERIAL_SETTLE_S)
                test_command[-1] = port
                connected = Path(port).exists if system_usb else monitor.serial_ready
            test = subprocess.Popen(
                test_command, cwd=test_cwd, env=test_env, start_new_session=True, stdout=subprocess.PIPE, stderr=test_stderr
            )
            if e2e_test is None:
                output_thread = threading.Thread(target=forward_test_output, args=(test.stdout, result))
            else:
                output_thread = threading.Thread(target=forward_e2e_output, args=(test.stdout,))
            output_thread.start()
            if usb_cdc:
                port = wait_usb_serial(emulator, get_port, deadline, True, test=test)
                if system_cdc:
                    tty_link.symlink_to(port)
                else:
                    usb_serial.start()
            status = wait_for_test(test, emulator, args.timeout, deadline, connected)
            if status != 0 or not usb_e2e or attempt:
                break
            output_thread.join()
            monitor.set_cable(False)
            wait_usb_serial(emulator, get_port, deadline, False)
            time.sleep(1)
            monitor.set_cable(True)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"test runner: {error}", file=sys.stderr)
        status = 1
    finally:
        stop(test)
        if monitor is not None:
            monitor.stream.close()
        stop(emulator)
        if usb_dir is not None:
            usb_dir.cleanup()
        if output_thread is not None:
            output_thread.join()
        for descriptor in descriptors:
            os.close(descriptor)

    if e2e_test is not None:
        print_e2e_result(args.unit, status == 0)
        return status

    test_passed = status == 0 and result["passed"] and not result["failed"]
    audio_passed = audio_path is None or (test_passed and check_audio(audio_path, result["audio_expect"]))
    if audio_path is not None and (audio_passed or not test_passed):
        shutil.rmtree(audio_path.parent)
    if status != 0:
        return status
    return 0 if test_passed and audio_passed else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
