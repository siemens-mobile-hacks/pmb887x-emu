# Usage

## Command line

```sh
pmb887x-emu --help
pmb887x-emu -f fullflash.bin
pmb887x-emu -f fullflash.bin --dry-run
```

Replace `fullflash.bin` and `second.bin` with paths to your flash images.
Use `--device NAME` or `--device path/to/config.toml` to override automatic detection.
Use `--dry-run` to print the QEMU command without starting the emulator.

## OTP and EFA

The emulator reads OTP and EFA data from separate files next to the fullflash.

| Region | Default file | Override |
| --- | --- | --- |
| OTP0 | `fullflash.bin.cfi-otp0` | `--flash-otp0-file` |
| OTP1 | `fullflash.bin.cfi-otp1` | `--flash-otp1-file` |
| EFA | `fullflash.bin.cfi-efa` | `--flash-efa-file` |

```sh
pmb887x-emu -f fullflash.bin --flash-efa-file data.eep
```

Missing or empty files use the initial region data.
Use `--flash-otp0` and `--flash-otp1` to set initial OTP values.
A non-empty file takes precedence and must match the region size.
With `--rw`, the emulator creates each file on the first change and saves subsequent writes.

The options above select bank 0.
Use `--flash-N-otp0-file`, `--flash-N-otp1-file` or `--flash-N-efa-file` for banks 0 through 3.

## SIM card

The virtual SIM is enabled by default.
Use `--sim none` to disable it.
Operator-locked firmware may require a matching `--sim-operator` or `--sim-imsi`.

See [SIM card setup](sim-card.md).

## Memory card

Omit `--sdcard` to leave the slot empty.
Pass a partitioned image or a directory.
A directory appears as a writable 504 MiB FAT16 card.
The emulator can modify or delete files in that directory even without `--rw`.
Use a copy if you need to preserve the originals.

```sh
pmb887x-emu -f fullflash.bin --sdcard ./files
pmb887x-emu -f fullflash.bin --sdcard card.img --sdcard-type mmc
```

| `--sdcard-type` | Card |
| --- | --- |
| `sd` (default) | SDSC up to 2 GiB, SDHC up to 32 GiB, SDXC above |
| `mmc` | MMC 3.x up to 2 GiB, MMC 4.x above |
| `sdsc`, `sdhc`, `sdxc`, `mmc3`, `mmc4` | This kind of card; all of them also work with a directory |

Use an image size that is a multiple of 256 KiB up to 1 GiB, or a multiple of 512 KiB above.
The firmware must support SDHC and SDXC: the stock EL71, E71 and KE970 firmware does not.
The stock C81 firmware does not detect MMC cards larger than 2 GiB.

### Password and write protection

The phone can set a card password and write protection.
They are lost when the emulator exits, unless `--sdcard-state FILE` keeps them:

```sh
pmb887x-emu -f fullflash.bin --sdcard card.img --sdcard-state card.json
```

A missing file is created. It can also be edited while the emulator is stopped:

```json
{
  "password": "706d6238383778",
  "write_protect": { "temporary": false, "permanent": false, "groups": [] },
  "copy": false,
  "file_format": 0
}
```

| Field | Meaning |
| --- | --- |
| `password` | Up to 16 bytes in hex; empty means no password. A card with a password is locked at power-on. |
| `write_protect` | Protection of the whole card, and numbers of protected groups: 1 MiB each on `mmc3`, 512 KiB on `mmc4`. SD cards have no groups. |
| `copy`, `file_format` | CSD fields COPY, FILE_FORMAT_GRP and FILE_FORMAT; they do not change how the card works. |

### Create a 1 GiB FAT16 image

```sh
truncate -s 1G card.img
echo ',,6' | sfdisk card.img
mkfs.fat -F 16 --offset 2048 card.img
pmb887x-emu -f fullflash.bin --sdcard card.img
```

## Keyboard

| Phone key | Computer key |
|-----------|--------------|
| Navigation | Arrow keys |
| Navigation center | `Enter`, Numpad `Enter` or `Home` |
| Left soft key | `F1` or `Insert` |
| Right soft key | `F2` or `Page Up` |
| Send | `F3` or `Delete` |
| End call | `F4` or `Page Down` |
| Music | `F5` |
| Play/pause | `F6` |
| Push-to-talk | `F7` |
| Camera | `F8` |
| Browser | `F9` |
| Application (menu) | `F10` or `Menu` |
| Shift | `F11` |
| Video call | `F12` |
| Volume up | Numpad `+` |
| Volume down | Numpad `-` |
| `C` | Backspace |
| `0` | `0` or Numpad `0` |
| `1` / `2` / `3` | `1` / `2` / `3` or Numpad `7` / `8` / `9` |
| `4` / `5` / `6` | `4` / `5` / `6` or Numpad `4` / `5` / `6` |
| `7` / `8` / `9` | `7` / `8` / `9` or Numpad `1` / `2` / `3` |
| `*` | Numpad `*` |
| `#` | Numpad `/` |

On the SK65, `Enter` is the Enter key of the slide-out keyboard, and `Tab` is its left space key.

## Startup scenarios

Use `--startup NAME` to select a startup scenario.
The default is `ONLINE`.
Use `OFFLINE` to start without pressed keys or `PTEST` for the service-mode key combination when available.
Startup keys are pressed when firmware execution begins.
The release countdown starts when the keypad becomes ready.

### Test point

`--test-point` acts like shorting the flash test point on a phone.
The flash loses power and reads as `FF`.
The BootROM then finds no firmware and listens to the serial port again.

```sh
pmb887x-emu -f fullflash.bin --serial /dev/tnt0 --test-point --wait-for-serial
```

- The power returns one second of phone time after the BootROM first reads the flash.
  Waiting for the first serial byte with `--wait-for-serial` does not use up this second.
- It happens once per emulator start.
  If nothing boots over serial, the watchdog resets the phone about 3 seconds later and the firmware starts normally.
- Boards with NAND flash ignore the option.

## Accessories

Use `--accessory NAME` to select an accessory at startup or `none` to leave the connector empty.

```sh
pmb887x-emu -f fullflash.bin --accessory none
pmb887x-emu -f fullflash.bin --accessory data-cable
```

## Camera

Use `--camera` to choose what the camera lens of a phone with a camera sees.
Without it the camera sees darkness.

| Value | Picture |
|---|---|
| `image:FILE.png` | one still image |
| `video:FILE` | a video or animated file GStreamer can decode, looped and played in guest time: the same frames at the same guest moments on every host |
| `webcam` | the host webcam (GStreamer `autovideosrc`), newest frame at every sensor frame; the camera sees darkness until the webcam has opened |

The picture is scaled to fill the sensor frame, and the excess of the other aspect ratio is cropped around the centre.

```sh
pmb887x-emu -f fullflash.bin --camera image:photo.png
pmb887x-emu -f fullflash.bin --camera video:clip.mp4
pmb887x-emu -f fullflash.bin --camera webcam
```

`video:` and `webcam` need GStreamer with its base plugins; decoding a file also needs the plugins for its format (for example `gstreamer1.0-libav` on Debian and Ubuntu).
On macOS the first `--camera webcam` asks for camera access for the terminal that started the emulator.

## Serial

```sh
pmb887x-emu -f fullflash.bin --serial /dev/ttyUSB0
pmb887x-emu -f fullflash.bin --serial USART0=stdio --serial USART1=/dev/ttyUSB0 --serial USIF=pty
pmb887x-emu -f fullflash.bin --accessory usb-cable --serial USART0=/dev/tnt0 --serial USB=/dev/tnt2
```

Repeat `--serial PORT=BACKEND` in any order.
Omitting `PORT=` selects the first UART of the SoC: `USART0` on PMB887x, `ASC0` on E-GOLD, `UART1` on OMAP310.
`--usartd` takes this UART.

- For the UARTs, use their names from the SoC (`USART0`, `USART1` and `USIF` on PMB887x, `ASC0` and `ASC1` on E-GOLD, `UART1`, `UART2` and `UART3` on OMAP310) and a device path such as `/dev/ttyUSB0` or `COM4`, or select `stdio`, `pty` or `null`.
- For `USB`, connect a USB cable and wait for the modem to become ready before sending data.
  Use either `--serial USB=...` or [USB/IP](#usb).

QEMU assigns positional `-serial` arguments to the UARTs in that order.
Use `none` to skip USART0 and connect USART1 directly through QEMU.

```sh
pmb887x-emu -f fullflash.bin -- -serial none -serial /dev/ttyUSB0
```

A UART is connected through the pins of the SoC, as on the phone.
There is no output until the software selects the TXD function of a pin, and input is lost until it selects the RXD function.

## Bluetooth

### Two emulators

```sh
pmb887x-emu -f fullflash.bin &
pmb887x-emu -f fullflash.bin
```

Enable Bluetooth on both phones.
Make one discoverable and search for nearby devices on the other.

If the requested address is already in use, the built-in controller picks a random address for that instance.
The fullflash stays unchanged.
To always use a random address, run

```sh
pmb887x-emu -f fullflash.bin --bt-random-address
```

The address stays the same when you toggle Bluetooth.
Restarting the emulator may change it and require pairing again.

The built-in Bluetooth Classic controllers communicate directly over loopback.
No BlueZ installation or background service is required.

For two computers on a trusted LAN, pass each computer's own IPv4 address.

```sh
# Computer A
pmb887x-emu -f fullflash.bin --bt-lan 192.168.1.10

# Computer B
pmb887x-emu -f second.bin --bt-lan 192.168.1.11
```

Discovery uses UDP multicast on `239.255.66.33:42615`.
Each controller listens on a dynamically assigned TCP port for ACL connections.
Pairing and encryption events are simulated. The network carries ACL data in plaintext.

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
./build/pmb887x-emu -f fullflash.bin --bt-hci hci1
sudo setcap -r "$qemu"
```

Direct HCI works without BlueZ or `btproxy`.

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

Start one emulator with `--bt-vhci` to let Linux discover all phones on the same virtual network.
The adapter disappears when the process started with `--bt-vhci` exits.

```sh
pmb887x-emu -f fullflash.bin --bt-vhci
```

In another terminal, run `bluetoothctl` and select the new adapter.

```text
list
select <adapter-address>
power on
scan bredr
```

### Shared adapter

#### Built-in Bluetooth Classic

Run the Linux adapter in a separate process to keep it available across phone restarts.

```sh
build/qemu-install/bin/qemu-system-arm -machine none -nodefaults -display none -object bt-vhci,id=bt-host
```

Start the phones in another terminal. They share the adapter over loopback.

```sh
pmb887x-emu -f fullflash.bin &
pmb887x-emu -f second.bin
```

#### BlueZ with btvirt

Use distinct Bluetooth addresses with external controllers.

```sh
mkdir -p ~/.config/systemd/user

# Arch Linux (AUR, stable or git)
yay -S btvirt
# or: yay -S btvirt-git

# Debian 13
sudo apt install bluez-test-tools
```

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

pmb887x-emu -f fullflash.bin --bt-socket /tmp/bt-server-bredr &
pmb887x-emu -f second.bin --bt-socket /tmp/bt-server-bredr
```

#### RootCanal with btproxy

RootCanal runs the virtual network on TCP port 6402.
BlueZ's `btproxy` connects the Linux adapter to it.

```sh
mkdir -p ~/.config/systemd/user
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

pmb887x-emu -f fullflash.bin --bt-rootcanal 127.0.0.1:6402 &
pmb887x-emu -f second.bin --bt-rootcanal 127.0.0.1:6402
```

For a dedicated USB adapter managed by a separate service, see [btproxy setup](hardware.md#dedicated-usb-adapter-with-btproxy).

### Other controllers

```sh
# H4 server without WRITE_BD_ADDR support
pmb887x-emu -f fullflash.bin --bt-socket 127.0.0.1:6402
```

For a virtual USB Bluetooth adapter, [set up USB/IP](#linux-usbip-setup) first.

```sh
sudo modprobe btusb
pmb887x-emu -f fullflash.bin --bt-usb-ip 127.0.0.1:3241
```

## USB

Use [Serial](#serial) for the modem or USB/IP for the whole phone.
With `--usb-ip` alone, QEMU listens on a free port on `127.0.0.1` and prints the address.

```sh
pmb887x-emu -f fullflash.bin --accessory usb-cable --usb-ip
```

On Linux, the launcher enables automatic attachment for both `--usb-ip` and `--bt-usb-ip`.
If `usbip attach` fails, QEMU keeps running.
To attach manually or use another client, specify a fixed port and disable automatic attachment.

```sh
# Terminal 1
pmb887x-emu -f fullflash.bin --accessory usb-cable --usb-ip 127.0.0.1:3240 --no-usb-auto-attach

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
No calls, SMS, MMS or USSD.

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
- `--gsm-attach-reject CAUSE`: the cell refuses every GPRS attach with this GMM cause (3GPP TS 24.008 10.5.5.14), to see how the phone retries.
- `--gsm-access-reject N`: the cell answers the first N requests for a dedicated channel with Immediate Assignment Reject and a wait of 1 s.
- `--gsm-ccch-timeslots N`: the cell carries a CCCH on N timeslots (1 to 4, 3GPP TS 45.002 6.5.1). With 1, TS0 combines the CCCH with SDCCH/4; with more, the CCCHs are on TS0, TS2, TS4 and TS6 and SDCCH/8 is on TS1.

```sh
pmb887x-emu -f fullflash.bin --gsm-arfcn 600 --gsm-gsmtap 127.0.0.1
```

### Osmocom network

Run multiple emulators in one cell with calls, SMS, MMS, USSD and internet access.

```sh
(cd bts && docker compose up -d)
pmb887x-emu -f fullflash.bin --gsm-trxmux 127.0.0.1:5750 &
pmb887x-emu -f fullflash.bin --gsm-trxmux 127.0.0.1:5750 --sim-imsi 001010000001001
```

- Each emulator needs its own `--sim-imsi`.
- `--gsm-trxmux-cells N`: the phone joins N cells of the multiplexer at once and chooses between them; the multiplexer then has N cells fewer for other phones.
- Operator profiles work as is.
- A phone without settings gets them by SMS.

More in [bts/README.md](../bts/README.md).

### Other options

- `--gsm-osmotrx HOST:PORT`: TRX for an external `osmo-bts-trx`, one phone only.
- `--gsm-off`: no network.
- `--gsm-roaming PLMN[:ARFCN]`: add a cell of another operator next to the network, ARFCN 600 by default, for network search and manual operator selection. It rejects every registration with cause 11 (PLMN not allowed), so the phone puts it on the forbidden list of the SIM. Repeat the option for more operators.

```sh
pmb887x-emu -f fullflash.bin --gsm-roaming 00102 --gsm-roaming 00103:610
```
