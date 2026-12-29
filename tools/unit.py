#!/usr/bin/env python3

import argparse
from array import array
from contextlib import ExitStack, contextmanager
import fcntl
from functools import partial
import json
import math
import os
from pathlib import Path
import pty
import random
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import tty


ROOT = Path(__file__).resolve().parent.parent
UNIT_ROOT = ROOT / "bsp" / "unit"
QEMU_INSTALL_LOCK = ROOT / "build" / "qemu-install.lock"
NODE_MODULES_LOCK = ROOT / "build" / "node-modules.lock"
BT_VHCI_LOCK = Path(os.environ.get("XDG_RUNTIME_DIR", "/tmp")) / "pmb887x-emu-bt-vhci.lock"
AUDIO_COMMAND_PREFIX = b"# HOST-CMD: AUDIO_"
AUDIO_PLAY_COMMAND_PREFIX = b"# HOST-CMD: AUDIO_PLAY "
CHARGER_COMMAND_PREFIX = b"# HOST-CMD: DTR "
ACCESSORY_COMMAND_PREFIX = b"HOST-CMD: ACCESSORY "
UNIT_ACCESSORY_COMMAND_PREFIX = b"# " + ACCESSORY_COMMAND_PREFIX
AUDIO_CAPTURE_RATE_HZ = 48000
AUDIO_INPUT_RATE_HZ = 16000
PHONE_AUDIO_RATE_HZ = 8000
PHONE_SIM_OPERATOR = "00101"
PHONE_MSIN_DIGITS = 10
PHONE_NUMBERS = range(10 ** 8, 10 ** 9)
# On the E71 test bench a tone from the laptop loudspeaker reaches the laptop microphone 22 dB lower.
AUDIO_INPUT_COUPLING_DB = -22
AUDIO_DRAIN_S = 0.15
FIRMWARE_START_S = 5
BURNT_CHIP_MARKER = b"absolute maximum"
USB_SERIAL_SETTLE_S = 3
BSP_ROOT = ROOT / "bsp"
TYPESCRIPT_INSTALL_MARKER = BSP_ROOT / "node_modules" / ".modules.yaml"
E2E_ROOT = BSP_ROOT / "e2e"
E2E_RUNNERS = {
    ".ts": [E2E_ROOT / "node_modules" / ".bin" / "tsx"],
    ".py": [sys.executable, "-u"],
}


LAUNCHER_LOG_PREFIX = re.compile(r"^\[[^]]*\] \[[a-z]+\] ")


def read_launcher_qemu_command(launcher_command):
    launcher = subprocess.run(
        [launcher_command[0], "--dry-run", *launcher_command[1:]], cwd=ROOT,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    if launcher.returncode:
        raise RuntimeError(launcher.stdout.strip())
    env = {}
    qemu_command = None
    separators = 0
    for line in launcher.stdout.splitlines():
        message = LAUNCHER_LOG_PREFIX.sub("", line)
        if message.startswith("-----"):
            separators += 1
            if separators == 2:
                break
        elif separators == 1 and message.startswith("export "):
            name, value = message.removeprefix("export ").split("=", 1)
            env[name] = value
        elif separators == 1:
            qemu_command = message.split(" ")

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
        backend = qemu_args[i + 1]
        if arg == "-serial" and backend.startswith("/dev/"):
            qemu_args[i + 1] = "pipe:" + backend
        elif arg == "-chardev" and backend.startswith("serial,") and ",path=/dev/" in backend.replace(",,", ""):
            qemu_args[i + 1] = "pipe," + backend.removeprefix("serial,")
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


def open_pty(stack):
    master, slave = pty.openpty()
    stack.callback(os.close, master)
    stack.callback(os.close, slave)
    tty.setraw(slave)
    return master, os.ttyname(slave)


class SerialPair:
    def __init__(self, stack):
        self.qemu_master, self.qemu_path = open_pty(stack)
        self.test_master, self.test_path = open_pty(stack)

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


def usb_serial_path(address, timeout):
    remote = usbip_remote(address)
    try:
        ports = subprocess.run(["usbip", "port"], capture_output=True, text=True, check=True, timeout=timeout)
    except subprocess.TimeoutExpired as error:
        raise TimeoutError("usbip port timed out") from error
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


class Emulator(subprocess.Popen):
    burnt_chip = None

    def forward_output(self, source, target, prefix=b""):
        for line in source:
            target.write(prefix + line)
            target.flush()
            if BURNT_CHIP_MARKER in line:
                self.burnt_chip = line.decode(errors="replace").strip()


def check_burnt_chip(emulator):
    if emulator.burnt_chip:
        raise RuntimeError(f"a chip burnt: {emulator.burnt_chip}")


def check_emulator(emulator):
    check_burnt_chip(emulator)
    status = emulator.poll()
    if status is not None:
        raise RuntimeError(f"QEMU exited with status {status} before the test finished")


def wait_usb_serial(emulator, get_port, deadline, connected, settle_s=0, test=None):
    previous = None
    last_error = None
    since = None
    while True:
        check_emulator(emulator)
        if test is not None and test.poll() is not None:
            raise RuntimeError(f"Test exited with status {test.returncode} before USB serial was ready")
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            path = get_port(remaining)
        except subprocess.CalledProcessError as error:
            last_error = (error.stderr or "").strip() or str(error)
            since = None
        else:
            now = time.monotonic()
            last_error = None
            if since is None or path != previous:
                previous = path
                since = now
            if now < deadline and bool(path) == connected and now - since >= settle_s:
                return path
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        time.sleep(min(0.1, remaining))

    state = "appear" if connected else "disappear"
    detail = f": {last_error}" if last_error else ""
    raise TimeoutError(f"USB serial port did not {state}{detail}")


class EmulatorMonitor:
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
            while "QMP" not in json.loads(self.stream.readline()):
                continue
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

    def set_accessory(self, name):
        self.execute("qom-set", path="/machine/peripheral/IO_CONNECTOR", property="accessory", value=name)

    def set_cable(self, connected):
        self.set_accessory("usb-cable" if connected else "none")

    def connect_cable(self):
        if not self.execute("qom-get", path="/machine/peripheral/USB_PORT", property="port.DEVICE"):
            self.set_cable(True)

    def set_charger(self, connected):
        self.execute("qom-set", path="/machine/peripheral/PMIC", property="charger", value=connected)

    def serial_ready(self):
        return any(port["label"] == "usb-serial" and port["frontend-open"]
                   for port in self.execute("query-chardev"))


class AudioInput:
    def __init__(self, directory, rate_hz=AUDIO_INPUT_RATE_HZ):
        self.path = directory / "microphone.wav"
        bytes_per_frame = 2
        header = struct.pack(
            "<4sI4s4sIHHIIHH4sI", b"RIFF", 0xFFFFFFFF, b"WAVE", b"fmt ", 16, 1, 1, rate_hz,
            rate_hz * bytes_per_frame, bytes_per_frame, 16, b"data", 0xFFFFFFFF
        )
        self.path.write_bytes(header)

    def play(self, argument):
        fields = dict(field.split("=", 1) for field in argument.split())
        frequency_hz = float(fields["hz"])
        frame_count = AUDIO_INPUT_RATE_HZ * int(fields["ms"]) // 1000
        amplitude = 32767 * 10 ** ((float(fields["db"]) + AUDIO_INPUT_COUPLING_DB) / 20)
        step = 2 * math.pi * frequency_hz / AUDIO_INPUT_RATE_HZ
        samples = array("h", (round(amplitude * math.sin(step * i)) for i in range(frame_count)))
        if sys.byteorder == "big":
            samples.byteswap()
        with open(self.path, "ab") as stream:
            stream.write(samples.tobytes())


def forward_test_output(source, result, monitor=None, audio_input=None):
    pending = b""
    while data := source.read1(4096):
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()
        lines = (pending + data).split(b"\n")
        pending = lines.pop()
        for line in lines:
            if line.startswith(b"not ok "):
                result["failed"] = True
            if line.startswith(b"# result: "):
                result["passed"] = b"PASS" in line and b"(0 failed)" in line
            if line.startswith(AUDIO_PLAY_COMMAND_PREFIX):
                if audio_input:
                    audio_input.play(line[len(AUDIO_PLAY_COMMAND_PREFIX):].decode())
            elif line.startswith(AUDIO_COMMAND_PREFIX):
                result["audio_commands"].append(line[len(AUDIO_COMMAND_PREFIX):].decode().strip())
            if monitor and line.startswith(CHARGER_COMMAND_PREFIX):
                monitor.set_charger(line[len(CHARGER_COMMAND_PREFIX):].strip() == b"1")
            if monitor and line.startswith(UNIT_ACCESSORY_COMMAND_PREFIX):
                monitor.set_accessory(line[len(UNIT_ACCESSORY_COMMAND_PREFIX):].decode().strip())


def forward_e2e_output(source, monitor):
    for line in source:
        if monitor and line.startswith(ACCESSORY_COMMAND_PREFIX):
            monitor.set_accessory(line[len(ACCESSORY_COMMAND_PREFIX):].decode().strip())
        sys.stdout.buffer.write(b"# " + line.rstrip(b"\n") + b"\n")
        sys.stdout.buffer.flush()


def print_e2e_result(unit, passed):
    if passed:
        print(f"ok 1 - {unit}\n1..1\n# result: PASS (0 failed)", flush=True)
    else:
        print(f"not ok 1 - {unit}\n1..1\n# result: FAIL (1 failed)", flush=True)


def wait_for_test(test, emulators, timeout, deadline, connected=None):
    while True:
        test_status = test.poll()
        if test_status is not None:
            for emulator in emulators:
                check_burnt_chip(emulator)
            return test_status
        for emulator in emulators:
            check_emulator(emulator)
        if connected and not connected():
            print("USB serial port disconnected during the test", file=sys.stderr)
            return 1

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            print(f"timeout after {timeout} seconds", file=sys.stderr)
            return 124
        time.sleep(min(0.1, remaining))


def check_audio(audio_path, commands):
    import audio_check

    if not commands:
        print("not ok - audio capture requested, but the test printed no AUDIO host commands")
        return False
    if not audio_path.is_file():
        print(f"not ok - QEMU wrote no audio to {audio_path}")
        return False

    passed, messages = audio_check.check_recording(audio_path, commands)
    for message in messages:
        print(f"# audio: {message}")
    if not passed:
        print(f"not ok - recorded audio matches the AUDIO host commands, kept {audio_path}")
    return passed


def wait_flock(lock, mode, path):
    try:
        fcntl.flock(lock, mode | fcntl.LOCK_NB)
    except BlockingIOError:
        print(f"waiting for {path}", file=sys.stderr, flush=True)
        fcntl.flock(lock, mode)


def lock_resource(path, exclusive=False, build=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    lock = open(path, "w")
    if build is not None:
        wait_flock(lock, fcntl.LOCK_EX, path)
        if not build():
            lock.close()
            return None
    wait_flock(lock, fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH, path)
    return lock


def build_qemu():
    return subprocess.run([ROOT / "tools" / "build.sh"], cwd=ROOT).returncode == 0


def unit_build_dir(unit_root, device):
    return unit_root / "build" / device


def unit_build_lock(unit_root, device):
    return unit_root / "build" / f"{device}.lock"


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


def load_test_manifest(path):
    with path.open("rb") as stream:
        tests = tomllib.load(stream)
    for name, test in tests.items():
        if not isinstance(test, dict):
            raise ValueError(f"{name} must be a table")
        arguments = test.get("emulator_args", [])
        if not isinstance(arguments, list) or not all(isinstance(arg, str) for arg in arguments):
            raise ValueError(f"{name} emulator_args must be an array of strings")
        phones = test.get("phones", 1)
        if not isinstance(phones, int) or isinstance(phones, bool) or phones < 1:
            raise ValueError(f"{name} phones must be a positive integer")
    return tests


def parse_transports(defaults, options):
    def split_args(args):
        if "--" not in args:
            return args, []
        separator = args.index("--")
        return args[:separator], args[separator + 1:]

    defaults, qemu_defaults = split_args(defaults)
    options, qemu_options = split_args(options)
    overrides = {arg.partition("=")[0] for arg in options} & {"--usb-ip", "--no-usb-auto-attach"}
    launcher = [arg for arg in defaults if arg not in overrides] + options

    parser = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    parser.add_argument("--serial", action="append", default=[])
    parser.add_argument("--bt-vhci", action="store_true")
    ports, launcher = parser.parse_known_args(launcher)
    flags = {arg.partition("=")[0] for arg in launcher}
    if ports.bt_vhci:
        if os.environ.get("BT_HOST_ADDRESS"):
            ports.bt_vhci = False
        elif flags.intersection({"--bt-hci", "--bt-rootcanal", "--bt-socket", "--bt-usb-ip"}):
            raise ValueError("External Bluetooth controller requires BT_HOST_ADDRESS")
        else:
            launcher.append("--bt-vhci")

    ports.usb_serial = "USB={pty}" in ports.serial
    if ports.usb_serial:
        ports.serial.remove("USB={pty}")
    ports.direct_usb = "--usb-ip" in defaults
    ports.usb_ip = "--usb-ip" in flags
    managed_usb = ports.direct_usb or ports.usb_serial
    if managed_usb and any(spec.startswith("USB=") for spec in ports.serial):
        raise ValueError("USB tests manage their own serial endpoint")
    ports.auto_cable = managed_usb and "--accessory" not in flags
    return ports, launcher, qemu_defaults + qemu_options


def find_e2e_test(name):
    for suffix in E2E_RUNNERS:
        path = E2E_ROOT / name / (name + suffix)
        if path.is_file():
            return path
    return None


def typescript_dependencies_installed():
    lockfile = BSP_ROOT / "pnpm-lock.yaml"
    return TYPESCRIPT_INSTALL_MARKER.is_file() and \
        lockfile.stat().st_mtime_ns <= TYPESCRIPT_INSTALL_MARKER.stat().st_mtime_ns


def install_typescript_dependencies():
    if typescript_dependencies_installed():
        return True
    command = ["pnpm", "--dir", BSP_ROOT, "install", "--frozen-lockfile", "--prefer-offline"]
    if subprocess.run(command, cwd=ROOT).returncode != 0:
        return False
    TYPESCRIPT_INSTALL_MARKER.touch()
    return True


def copy_sdcard(stack, launcher):
    directory = stack.enter_context(tempfile.TemporaryDirectory(prefix="unit-sdcard-"))
    image = launcher.index("--sdcard") + 1
    launcher[image] = shutil.copy(ROOT / launcher[image], directory)


class TestRun:
    def __init__(self, stack, args, ports, launcher, qemu, script, audio_input=None, label=None):
        self.env = os.environ.copy()
        for key in (
            "PMB887X_USB_IP", "PMB887X_USB_SERIAL", "PMB887X_USB_TTY_LINK", "PMB887X_BT_VHCI", "PMB887X_AUDIO_INPUT"
        ):
            self.env.pop(key, None)
        self.usb_serial = ports.usb_serial
        self.usb_ip = None
        self.timeout = args.timeout
        self.uart = SerialPair(stack)
        self.uart.start()
        self.usb_pair = None
        self.serial_fds = {}
        self.monitor = None
        self.audio_input = audio_input
        if audio_input:
            self.env["PMB887X_AUDIO_INPUT"] = "1"
        self.result = {"failed": False, "passed": False, "audio_commands": []}

        command = [ROOT / "build" / "pmb887x-emu", "--device", args.device, "--serial", self.uart.qemu_path]
        if args.fullflash:
            command.extend(["--fullflash", args.fullflash.expanduser()])
        if not script:
            command.append("-W")
        command.extend(launcher)
        self.connect_ports(stack, command, ports)

        if script and self.usb_serial:
            self.env["PMB887X_USB_MODEL"] = args.device.split("-", 1)[-1]
            if ports.auto_cable:
                command.extend(["--accessory", "none"])

        monitor_path = None
        if ports.direct_usb or self.usb_serial or ports.bt_vhci or not args.wasm:
            runtime = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="unit-")))
            if self.usb_serial and ports.usb_ip and not script:
                self.env["PMB887X_USB_TTY_LINK"] = str(runtime / "serial")
            monitor_path = runtime / "qmp"
            qemu.extend(["-qmp", f"unix:{monitor_path},server=on,wait=off"])
        if qemu:
            command.extend(["--", *qemu])

        emulator_env = None
        if args.wasm:
            command, emulator_env = wasm_emulator_command(command, args.wasm.resolve())
        stdout, stderr = (subprocess.PIPE, subprocess.STDOUT) if label else (None, subprocess.PIPE)
        self.emulator = Emulator(
            command, cwd=ROOT, env=emulator_env, start_new_session=True, stdout=stdout, stderr=stderr
        )
        if label:
            output = (self.emulator.stdout, sys.stdout.buffer, f"[{label}] ".encode())
        else:
            output = (self.emulator.stderr, sys.stderr.buffer)
        output_thread = threading.Thread(target=self.emulator.forward_output, args=output, daemon=True)
        output_thread.start()
        stack.callback(output_thread.join, timeout=5)
        stack.callback(stop, self.emulator)
        if script:
            time.sleep(FIRMWARE_START_S)
        self.deadline = time.monotonic() + args.timeout
        if monitor_path:
            self.monitor = EmulatorMonitor(monitor_path, self.emulator, self.deadline)
            stack.callback(self.monitor.stream.close)
            if ports.bt_vhci:
                self.env["PMB887X_BT_VHCI"] = self.monitor.execute("qom-get", path="/objects/bt-host", property="address")
            if ports.usb_ip:
                self.usb_ip = self.monitor.execute("qom-get", path="/objects/usb-host", property="listen")
                if ports.direct_usb:
                    self.env["PMB887X_USB_IP"] = self.usb_ip
            if ports.auto_cable:
                self.monitor.connect_cable()

    def connect_ports(self, stack, command, ports):
        if self.usb_serial and not ports.usb_ip:
            self.usb_pair = SerialPair(stack)
            command.extend(["--serial", f"USB={self.usb_pair.qemu_path}"])
            self.env["PMB887X_USB_SERIAL"] = self.usb_pair.test_path

        for spec in ports.serial:
            port, _, backend = spec.partition("=")
            if backend == "{pty}":
                master, path = open_pty(stack)
                os.set_blocking(master, False)
                self.serial_fds[port] = master
                spec = f"{port}={path}"
            command.extend(["--serial", spec])
        self.env["PMB887X_SERIAL_FDS"] = json.dumps(self.serial_fds)

    def usb_port(self, timeout):
        if self.usb_pair:
            return self.usb_pair.test_path if self.monitor.serial_ready() else None
        return usb_serial_path(self.usb_ip, timeout)

    @contextmanager
    def test_process(self, command, cwd, e2e=False):
        with subprocess.Popen(
            command, cwd=cwd, env=self.env, pass_fds=self.serial_fds.values(), start_new_session=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT if e2e else None,
        ) as test:
            if e2e:
                output = threading.Thread(target=forward_e2e_output, args=(test.stdout, self.monitor))
            else:
                output = threading.Thread(
                    target=forward_test_output, args=(test.stdout, self.result, self.monitor, self.audio_input)
                )
            output.start()
            try:
                yield test
            finally:
                stop(test)
                output.join()

    def run_unit(self, unit_root, binary):
        command = [unit_root.parent / "boot.sh", binary, "--device", self.uart.test_path]
        with self.test_process(command, unit_root) as test:
            if self.usb_serial:
                path = wait_usb_serial(self.emulator, self.usb_port, self.deadline, True, test=test)
                if self.usb_pair:
                    self.usb_pair.start()
                else:
                    Path(self.env["PMB887X_USB_TTY_LINK"]).symlink_to(path)
            status = wait_for_test(test, [self.emulator], self.timeout, self.deadline)
        if status:
            return status
        return 0 if self.result["passed"] and not self.result["failed"] else 1

    def run_e2e(self, script, phones=None):
        phones = phones or [self]

        def run(path, connected=None):
            command = [*E2E_RUNNERS[script.suffix], script, path, *(phone.uart.test_path for phone in phones[1:])]
            with self.test_process(command, script.parent, e2e=True) as test:
                emulators = [phone.emulator for phone in phones]
                return wait_for_test(test, emulators, self.timeout, self.deadline, connected)

        if not self.usb_serial:
            return run(self.uart.test_path)

        for attempt in range(2):
            if attempt:
                self.monitor.set_cable(False)
                wait_usb_serial(self.emulator, self.usb_port, self.deadline, False)
                time.sleep(1)
                self.monitor.set_cable(True)
            path = wait_usb_serial(self.emulator, self.usb_port, self.deadline, True, USB_SERIAL_SETTLE_S)
            if self.usb_pair and not attempt:
                self.usb_pair.start()
            status = run(path, self.monitor.serial_ready if self.usb_pair else Path(path).exists)
            if status:
                return status
        return 0


def run_phones(stack, args, ports, launcher, qemu, script, count):
    directory = Path(tempfile.mkdtemp(prefix="unit-phones-"))
    phones = []
    audio = []
    for index, number in enumerate(random.sample(PHONE_NUMBERS, count)):
        phone_dir = directory / f"phone{index + 1}"
        phone_dir.mkdir()
        microphone = AudioInput(phone_dir, PHONE_AUDIO_RATE_HZ)
        speaker = phone_dir / "speaker.wav"
        audio_options = (
            f"driver=wav,path={speaker},out.frequency={PHONE_AUDIO_RATE_HZ},out.channels=1,preserve-burst-gaps=on,"
            f"in-path={microphone.path}"
        )
        phone_launcher = [*launcher, "--sim-imsi", f"{PHONE_SIM_OPERATOR}{number:0{PHONE_MSIN_DIGITS}d}"]
        phone_qemu = [*qemu, "-audio", audio_options]
        phones.append(TestRun(stack, args, ports, phone_launcher, phone_qemu, script, label=f"phone {index + 1}"))
        audio.append({"microphone": str(microphone.path), "speaker": str(speaker)})
    phones[0].env["PMB887X_PHONES"] = json.dumps(audio)
    status = phones[0].run_e2e(script, phones)
    if status == 0:
        shutil.rmtree(directory)
    else:
        print(f"test runner: kept the phone audio in {directory}", file=sys.stderr)
    return status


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
    parser.add_argument("--unit-root", type=Path, default=UNIT_ROOT, help="directory with the ARM test CMake project; boot.sh in its parent loads the tests")
    parser.add_argument("--no-bsp-build", action="store_true", help="do not build the BSP unit test")
    parser.add_argument(
        "--audio-capture", action="store_true", help="record QEMU audio and check it against the AUDIO host commands"
    )
    parser.add_argument(
        "--audio-input", action="store_true", help="feed the QEMU microphone with the AUDIO_PLAY host commands"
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
        if args.audio_capture or args.audio_input:
            parser.error("--audio-capture and --audio-input are valid only for BSP unit tests")
        if args.fullflash is None:
            parser.error("e2e tests need --fullflash")

    args.unit_root = args.unit_root.resolve()
    build_dir = unit_build_dir(args.unit_root, args.device)
    manifest = (E2E_ROOT if e2e_test else args.unit_root) / "tests.toml"
    try:
        config = load_test_manifest(manifest).get(test_name, {}) if manifest.is_file() else {}
        defaults = [arg.replace("{build_dir}", str(build_dir)) for arg in config.get("emulator_args", [])]
        ports, launcher, qemu = parse_transports(defaults, emulator_args)
    except (OSError, ValueError) as error:
        parser.error(str(error))

    phones = config.get("phones", 1)
    if phones > 1 and (e2e_test is None or ports.usb_serial or ports.bt_vhci):
        parser.error(f"{args.unit}: several phones need an e2e test without USB serial or Bluetooth")

    resources = []
    if not args.wasm:
        resources.append((QEMU_INSTALL_LOCK, False, None if args.no_build else build_qemu))
    if e2e_test is None:
        build_test = None if args.no_bsp_build else partial(build_units, args.unit_root, args.device, [test_name])
        resources.append((unit_build_lock(args.unit_root, args.device), False, build_test))
    if e2e_test is None or e2e_test.suffix == ".ts":
        install = None if typescript_dependencies_installed() else install_typescript_dependencies
        resources.append((NODE_MODULES_LOCK, False, install))
    if ports.bt_vhci:
        resources.append((BT_VHCI_LOCK, True, None))
    locks = []
    for path, exclusive, build in resources:
        lock = lock_resource(path, exclusive, build)
        if lock is None:
            return 2
        locks.append(lock)

    audio_path = None
    audio_dir = None
    audio_options = []
    if args.audio_capture or args.audio_input:
        audio_dir = Path(tempfile.mkdtemp(prefix="unit-audio-"))
        audio_path = audio_dir / "audio.wav"
        audio_options = [f"driver=wav,path={audio_path},out.frequency={AUDIO_CAPTURE_RATE_HZ},preserve-burst-gaps=on"]

    try:
        with ExitStack() as stack:
            audio_input = None
            if args.audio_input:
                audio_input = AudioInput(audio_dir)
                audio_options.append(f"in-path={audio_input.path}")
            if audio_options:
                qemu.extend(["-audio", ",".join(audio_options)])
            elif phones == 1 and "-audio" not in qemu:
                qemu.extend(["-audio", "none"])
            if "--sdcard" in defaults:
                copy_sdcard(stack, launcher)
            if phones > 1:
                status = run_phones(stack, args, ports, launcher, qemu, e2e_test, phones)
            elif e2e_test:
                status = TestRun(stack, args, ports, launcher, qemu, e2e_test).run_e2e(e2e_test)
            else:
                run = TestRun(stack, args, ports, launcher, qemu, e2e_test, audio_input)
                status = run.run_unit(args.unit_root, build_dir / (test_name + ".bin"))
                if audio_path and status == 0:
                    time.sleep(AUDIO_DRAIN_S)
    except TimeoutError as error:
        print(f"test runner: {error}", file=sys.stderr)
        status = 124
    except (OSError, RuntimeError, ValueError) as error:
        print(f"test runner: {error}", file=sys.stderr)
        status = 1
    if e2e_test:
        print_e2e_result(args.unit, status == 0)
    if args.audio_capture and status == 0 and not check_audio(audio_path, run.result["audio_commands"]):
        return 1
    if audio_dir:
        shutil.rmtree(audio_dir)
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
