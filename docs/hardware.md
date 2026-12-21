# Hardware notes

## Siemens fullflash

To supply the original ESN and IMEI manually, run

```sh
pmb887x-emu -f EL71.bin --siemens-esn=12345678 --siemens-imei=490154203237518
```

See [OTP recovery and key recalculation](recalc-siemens-fullflash.md) for `--siemens-recalc` and the [recalculation algorithm](recalc-algorithm.md) for details.

## LG fullflash

LG firmware uses a provisioned EFA region.
For a separate 32 KiB `.eep` image, pass its path with `--flash-efa-file`.

```sh
pmb887x-emu -f KE970.bin --flash-efa-file KE970.eep
```

If the KE970 dump contains a 128 MiB flash image followed by 32 KiB of EFA data, split it before launch.

```sh
dd if=dump.bin of=KE970.bin bs=1M count=128
dd if=dump.bin of=KE970.bin.cfi-efa bs=1M skip=128
stat -c '%n %s' KE970.bin KE970.bin.cfi-efa
# KE970.bin 134217728
# KE970.bin.cfi-efa 32768
pmb887x-emu -f KE970.bin
```

## Accessories

Open the device TOML file in [hwdb/lib/data/board](../hwdb/lib/data/board/) and follow `extends` and `mixins` to the other settings.
`extends` names the one board to inherit from, usually a base board in `include/`.
`mixins` lists parts from `include/mixins/` that a board adds, such as signal names or a battery circuit.
Under `[peripheral.IO_CONNECTOR]`, `default` selects the startup accessory and the keys in `accessories` are valid [`--accessory` values](usage.md#accessories).

## Serial ports

`USIF` is available on PMB8876.
The BRF6150 Bluetooth controller occupies `USART1` when connected.

## Dedicated USB adapter with btproxy

Use this setup if a separate service manages the adapter.
Keep the adapter powered off in the desktop Bluetooth settings.
`btproxy` takes control when the emulator connects and releases it on disconnect.
Only one emulator can use the adapter at a time.

### Manual start

```sh
# Terminal 1
sudo modprobe btusb
sudo btproxy -i hci1 --unix="$XDG_RUNTIME_DIR/bt-hci1"

# Terminal 2
pmb887x-emu -f EL71.bin --bt-socket "$XDG_RUNTIME_DIR/bt-hci1" -- -global brf6150.external-radio=on
```

### Start with systemd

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
