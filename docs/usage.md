# Usage

## Command line

```sh
pmb887x-emu --help
pmb887x-emu -f EL71.bin
pmb887x-emu -f EL71.bin --siemens-esn=12345678 --siemens-imei=490154203237518
```

The launcher detects the board from Siemens model metadata or the board's `patterns`.
Use `--device` to override detection or load a custom board file.
Use `--dry-run` to print the QEMU command without launching QEMU or connecting to `btvirt`.

## OTP and EFA

OTP0, OTP1 and EFA are separate NOR flash regions outside the main array stored in the fullflash image.

With `--rw`, FLASH0 stores changes in raw sidecars next to the fullflash:

- `EL71.bin.cfi-otp0`
- `EL71.bin.cfi-otp1`
- `EL71.bin.cfi-efa`

Files are created on the first successful data change. A missing or empty file uses the initial value from `--flash-otp0`, `--flash-otp1`, `--siemens-esn` or `--siemens-imei`. A non-empty file overrides the initial value and must match the flash geometry. Without `--rw`, files are loaded but not changed.

Use `--flash-N-otp0-file`, `--flash-N-otp1-file` and `--flash-N-efa-file` to override paths for banks 0-3. FLASH0 also accepts the names without `-0`. Passing a file for an unsupported region is an error.

## Real world example
Let's assume you have a fullflash. Siemens mobile devices are paranoid and the firmware has hardware binding:
the keys stored in the fullflash must match the ESN and IMEI of the phone.

The emulator handles this for you: by default it recovers the original OTP from the fullflash and caches the ESN,
so this simply works:
```
pmb887x-emu --fullflash EL71.bin
```

The result and available identity data are saved as TOML next to the fullflash in a `.esn` file.
The cached ESN is reused while its `HASH` matches the fullflash.

Use `--siemens-recalc` to recalculate the keys for the emulator identity instead.
Details: [docs/recalc-siemens-fullflash.md](recalc-siemens-fullflash.md).
The algorithm itself is described in [docs/recalc-algorithm.md](recalc-algorithm.md).

If you know the original ESN and IMEI of your phone, you can run the emulator with them and nothing needs to be recalculated:
```
pmb887x-emu --fullflash EL71.bin --siemens-esn=12345678 --siemens-imei=490154203237518
```

LG phones do not need ESN/IMEI, but they need a provisioned EFA region to work correctly (though not strictly required to boot) - commonly seen as separate 32K `.eep` image (unencrypted, a valid one should begin with `FF` bytes and contain model/version info around 0x72A0) or appended as 32K tail at the end of a `.bin` dump.

If you have a `.bin` flash you need to split it into two files, eg. for KE970:

```sh
dd if="KE970P40-07-V10j-XXX-XX JUL 15 2008.bin" of=KE970.bin          bs=1M count=128
dd if="KE970P40-07-V10j-XXX-XX JUL 15 2008.bin" of=KE970.bin.cfi-efa  bs=1M skip=128

stat -c '%n %s' KE970.bin KE970.bin.cfi-efa
# KE970.bin 134217728
# KE970.bin.cfi-efa 32768
```

Then run the emulator like this:
```
pmb887x-emu --fullflash KE970.bin --device lg-ke970
```

The virtual SIM is enabled by default. Use `--sim none` to disable it. Operator-locked firmware may require matching `--sim-operator` or `--sim-imsi`.

See [SIM card setup](sim-card.md).

## Memory card
`--sdcard` puts a memory card into the phone's slot.
Without it the slot stays empty.

The option takes:
- a card image, partitioned and formatted like a real card;
- a directory, presented as a 504 MB FAT16 card whose changes are lost on exit.

`--sdcard-type mmc` presents the image or FAT16 directory as an MMC card. For images up to 2 GiB the MMC CSD must be able to encode the exact image size. Larger MMC images use 512-byte sectors.

SD card limitations:
- An image larger than 2 GiB becomes an SDHC card, which these phones do not support.
- The image size must be a power of two, or a multiple of 256 KiB up to 1 GiB.

Create a 1 GiB card with one FAT16 partition:

```
truncate -s 1G card.img
echo ',,6' | sfdisk card.img
mkfs.fat -F 16 --offset 2048 card.img
pmb887x-emu --fullflash EL71.bin --device siemens-el71 --sdcard card.img
```

## Keyboard
You can press phone keys using the following computer keyboard shortcuts. Only keys available on the selected board are
active.

| Phone key | Computer key |
|-----------|--------------|
| Navigation | Arrow keys |
| Navigation center | `Enter` or Numpad `Enter` |
| Left soft key | `F1` |
| Right soft key | `F2` |
| Send | `F3` |
| End call | `F4` |
| Music | `F5` |
| Play/pause | `F6` |
| Push-to-talk | `F7` |
| Camera | `F8` |
| Browser | `F9` |
| Volume up | Numpad `+` |
| Volume down | Numpad `-` |
| `C` | Backspace |
| `0` | `0` or Numpad `0` |
| `1` / `2` / `3` | `1` / `2` / `3` or Numpad `7` / `8` / `9` |
| `4` / `5` / `6` | `4` / `5` / `6` or Numpad `4` / `5` / `6` |
| `7` / `8` / `9` | `7` / `8` / `9` or Numpad `1` / `2` / `3` |
| `*` | Numpad `*` |
| `#` | Numpad `/` |

## Startup scenarios

Use `--startup NAME` to select a startup scenario. `ONLINE` is used by default. Supported boards may also provide
`PTEST` for the service-mode key combination and `OFFLINE` for starting without pressed keys.

Startup keys are pressed when firmware execution begins. The release countdown starts when the keypad becomes ready.

## Accessories

Use `--accessory NAME` to select what is plugged into the system connector at boot.
The default is `data-cable` on Siemens boards and the KE800, and `none` on the KE970.
Use `none` to leave the connector empty.

| Siemens boards | Accessories |
|----------------|-------------|
| E71, EL71, M72, S68, CL61 | `none`, `data-cable`, `usb-cable`, `usb-cable-nc`, `boot-box`, `tty`, `music-cable`, `headset-mono`, `headset-stereo`, `atc-device` |
| C81, M81, S75, SL75 | `none`, `data-cable`, `usb-cable`, `boot-box`, `desktop-charger`, `tty`, `tty-x55`, `music-set`, `headset-mono`, `headset-stereo`, `atc-device`, `a2i-device` |
| C65, C72, C75, CX65, CX70, M65, ME75, S65, SL65, CX75, M75 | `none`, `data-cable`, `usb-cable`, `boot-box`, `desktop-charger`, `tty`, `tty-x55`, `music-set`, `headset-mono`, `headset-stereo`, `atc-device`, `a2i-device` |

| LG boards | Accessories |
|-----------|-------------|
| KE800 | `none`, `data-cable`, `usb-cable`, `headset-stereo` |
| KE970 | `none`, `headset-stereo`, `data-cable` |

Other boards have no accessories yet.

## Serial

```sh
pmb887x-emu -f EL71.bin --serial /dev/ttyUSB0
pmb887x-emu -d generic-pmb8876 --serial USART0=stdio --serial USART1=/dev/ttyUSB0 --serial USIF=pty
pmb887x-emu -f EL71.bin --accessory usb-cable --serial USART0=/dev/tnt0 --serial USB=/dev/tnt2
```

Repeat `--serial PORT=BACKEND` in any order.

| Port | Availability |
| --- | --- |
| `USART0` | Default when you omit `PORT=`. Reserved by `--usartd`. |
| `USART1` | Used by Bluetooth on the EL71. |
| `USIF` | PMB8876 only. |
| `USB` | Requires a connected USB cable. Mutually exclusive with [USB/IP](#usb). |

For USART0, USART1 and USIF, use a device path such as `/dev/ttyUSB0` or `COM4`, or select `stdio`, `pty` or `null`.
USB uses the built-in CDC ACM and Siemens DCA-140 drivers and discards input until the modem is ready.

QEMU assigns positional `-serial` arguments to USART0, USART1 and USIF in that order.
Use `none` to skip USART0 and connect USART1 directly through QEMU.

```sh
pmb887x-emu -d generic-pmb8876 -- -serial none -serial /dev/ttyUSB0
```

## Bluetooth

Enable Bluetooth and visibility on the EL71.

### Dedicated Linux adapter

Use a spare adapter for `--bt-hci`.
QEMU takes exclusive control of the adapter through `HCI_CHANNEL_USER`.
This disconnects existing devices on that adapter.
Linux regains control when QEMU closes the channel.

Linux requires `CAP_NET_ADMIN` on the QEMU process.
File capabilities apply to every launch of that binary and allow changes to host networking.
Use a private build and check the adapter index after a reboot or reconnect.

```sh
qemu=build/qemu-install/bin/qemu-system-arm
chmod 0700 "$qemu"
sudo setcap cap_net_admin=ep "$qemu"
ls /sys/class/bluetooth
./build/pmb887x-emu -f EL71.bin --bt-hci hci1
sudo setcap -r "$qemu"
```

Direct HCI works without BlueZ or `btproxy`.
Only the built-in virtual controllers for `--bt-vhci` and standalone `--bt-usb-ip` require the `qemu/third_party/bluez` submodule at build time.

### Virtual Linux adapter

Grant the active local user access to `/dev/vhci` for `--bt-vhci` or [a shared adapter](#shared-adapter).

```sh
echo 'SUBSYSTEM=="misc", KERNEL=="vhci", TAG+="uaccess", OPTIONS+="static_node=vhci"' | sudo tee /etc/udev/rules.d/70-vhci.rules
echo hci_vhci | sudo tee /etc/modules-load.d/hci_vhci.conf
sudo udevadm control --reload-rules
sudo modprobe hci_vhci
sudo udevadm trigger --action=add --subsystem-match=misc --sysname-match=vhci
sudo udevadm settle
getfacl /dev/vhci
```

Create an adapter for the lifetime of one emulator.

```sh
pmb887x-emu -f EL71.bin --bt-vhci
```

In another terminal, run `bluetoothctl` and select the new adapter.

```text
list
select <adapter-address>
power on
scan bredr
```

### Shared adapter

Choose one of the two setups below to keep a Linux adapter running across emulator restarts.
Each phone gets its own controller on the same virtual network.
Use flash images with distinct Bluetooth addresses.

```sh
mkdir -p ~/.config/systemd/user
```

#### BlueZ with btvirt

```sh
# Arch Linux (AUR, stable or git)
yay -S btvirt
# or: yay -S btvirt-git

# Debian 13
sudo apt install bluez-test-tools
```

On Linux, the launcher selects `/tmp/bt-server-bredr` at startup if the socket belongs to the current user.
An explicit Bluetooth backend takes precedence.
If the connection fails, the emulator starts without it.

Save `~/.config/systemd/user/btvirt.service`.

```ini
[Unit]
Description=Shared BlueZ adapter

[Service]
UMask=0077
ExecStart=/usr/bin/btvirt -B -l1 -s
Restart=on-failure
RestartSec=5

[Install]
WantedBy=default.target
```

```sh
systemctl --user daemon-reload
systemctl --user enable --now btvirt.service

pmb887x-emu -f EL71-A.bin &
pmb887x-emu -f EL71-B.bin
```

#### RootCanal with btproxy

RootCanal runs the virtual network on TCP port 6402.
BlueZ's `btproxy` connects the Linux adapter to it.

```sh
# Arch Linux (x86-64)
sudo pacman -S bluez-utils uv
```

Save `~/.config/systemd/user/rootcanal.service`.

```ini
[Unit]
Description=RootCanal Bluetooth network

[Service]
ExecStart=/usr/bin/uv run --no-project --with rootcanal python -m rootcanal
Restart=on-failure
RestartSec=5
```

Save `~/.config/systemd/user/btproxy.service`.
The proxy retries while `uv` downloads RootCanal on first use.

```ini
[Unit]
Description=Linux Bluetooth adapter for RootCanal
Wants=rootcanal.service
After=rootcanal.service

[Service]
ExecStart=/usr/bin/btproxy -c 127.0.0.1 -p 6402
Restart=always
RestartSec=5

[Install]
WantedBy=default.target
```

```sh
systemctl --user daemon-reload
systemctl --user enable --now btproxy.service
bluetoothctl list

pmb887x-emu -f EL71-A.bin --bt-rootcanal 127.0.0.1:6402 &
pmb887x-emu -f EL71-B.bin --bt-rootcanal 127.0.0.1:6402
```

### Dedicated USB adapter with btproxy

Use this setup if a separate service manages the adapter.
Keep the adapter powered off in the desktop Bluetooth settings.
`btproxy` takes control when the emulator connects and releases it on disconnect.
Only one emulator can use the adapter at a time.

#### Manual start

```sh
# Terminal 1
sudo modprobe btusb
sudo btproxy -i hci1 --unix="$XDG_RUNTIME_DIR/bt-hci1"

# Terminal 2
pmb887x-emu -f EL71.bin --bt-socket "$XDG_RUNTIME_DIR/bt-hci1" -- -global brf6150.external-radio=on
```

#### Start with systemd

Save `/etc/systemd/system/btproxy@.service`.
Members of `uucp` can connect to the socket.

```ini
[Unit]
Description=Bluetooth proxy for %i
BindsTo=sys-subsystem-bluetooth-devices-%i.device
After=sys-subsystem-bluetooth-devices-%i.device bluetooth.service

[Service]
DynamicUser=yes
Group=uucp
AmbientCapabilities=CAP_NET_ADMIN CAP_NET_RAW
RuntimeDirectory=btproxy-%i
RuntimeDirectoryMode=0750
ExecStartPre=/usr/bin/btmgmt -i %i power off
ExecStart=/usr/bin/btproxy -i %i --unix=%t/btproxy-%i/hci

[Install]
WantedBy=sys-subsystem-bluetooth-devices-%i.device
```

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now btproxy@hci1.service
pmb887x-emu -f EL71.bin --bt-socket /run/btproxy-hci1/hci -- -global brf6150.external-radio=on
```

### Other controllers

```sh
# H4 server without WRITE_BD_ADDR support
pmb887x-emu -f EL71.bin --bt-socket 127.0.0.1:6402
```

For a virtual USB Bluetooth adapter, [set up USB/IP](#linux-usbip-setup) first.

```sh
sudo modprobe btusb
pmb887x-emu -f EL71.bin --bt-usb-ip 127.0.0.1:3241
```

## USB

Use [Serial](#serial) for the modem or USB/IP for the whole phone.
With `--usb-ip` alone, QEMU listens on a free port on `127.0.0.1` and prints the address.

```sh
pmb887x-emu -f EL71.bin --accessory usb-cable --usb-ip
```

On Linux, the launcher enables automatic attachment for both `--usb-ip` and `--bt-usb-ip`.
If `usbip attach` fails, QEMU keeps running.
To attach manually or use another client, specify a fixed port and disable automatic attachment.

```sh
# Terminal 1
pmb887x-emu -f EL71.bin --accessory usb-cable --usb-ip 127.0.0.1:3240 --no-usb-auto-attach

# Terminal 2
sudo modprobe vhci_hcd
usbip list -r 127.0.0.1
sudo usbip attach -r 127.0.0.1 -b 1-1
```

### Linux USB/IP setup

Install `usbip` on the emulator's PATH.
The following rules let the current user import USB devices from any USB/IP server without sudo.

```sh
user=$(id -un)
echo vhci_hcd | sudo tee /etc/modules-load.d/vhci_hcd.conf
echo "d /run/vhci_hcd 0700 $user root -" | sudo tee /etc/tmpfiles.d/usbip.conf
sudo systemd-tmpfiles --create /etc/tmpfiles.d/usbip.conf
sudo tee /etc/udev/rules.d/70-usbip-vhci.rules <<EOF
ACTION=="bind", SUBSYSTEM=="platform", KERNEL=="vhci_hcd.0", DRIVER=="vhci_hcd", RUN+="/usr/bin/chown $user /sys%p/attach"
EOF
sudo udevadm control --reload-rules
sudo modprobe vhci_hcd
sudo udevadm trigger --action=bind --subsystem-match=platform --sysname-match=vhci_hcd.0
sudo udevadm settle
```

## GSM network

### Built-in cell

Runs by default: network 001-01, GPRS through the host.
No calls, SMS or MMS.

Internet profile on the phone:

| Setting | Value |
| --- | --- |
| APN | any |
| User, password | any |
| Proxy | off |

Modem: `AT+CGDCONT=1,"IP","internet"`.

Cell options:

- `--gsm-arfcn N`: channel, default 512 (DCS1800).
  GSM850 is 128–251, GSM900 is 0–124 and 975–1023, DCS1800 is 512–885.
- `--gsm-pcs1900`: `--gsm-arfcn` 512–810 is a PCS1900 channel.
- `--gsm-gsmtap HOST`: copy of the air traffic as GSMTAP to UDP port 4729, for example for Wireshark.

```sh
build/pmb887x-emu -f CX75.bin --gsm-arfcn 600 --gsm-gsmtap 127.0.0.1
```

### Osmocom network

Calls, SMS, MMS and internet; several emulators in one cell.

```sh
(cd bts && docker compose up -d)
build/pmb887x-emu -f EL71.bin --gsm-trxmux 127.0.0.1:5750
build/pmb887x-emu -f EL71.bin --gsm-trxmux 127.0.0.1:5750 --sim-imsi 001010000001001
```

- Each emulator needs its own `--sim-imsi`.
- Operator profiles work as is.
- A phone without settings gets them by SMS.

More in [bts/README.md](../bts/README.md).

### Other options

- `--gsm-osmotrx HOST:PORT`: TRX for an external `osmo-bts-trx`, one phone only.
- `--gsm-off`: no network.
