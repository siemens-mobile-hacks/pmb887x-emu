# SIM cards

## Virtual SIM

The virtual SIM is enabled by default. Use `--sim none` for an empty slot.

For operator-locked firmware, set MCC+MNC (five or six digits):

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin --sim-operator 26201
```

The default IMSI has 15 digits and starts with the operator code.
An explicit IMSI starts with the same code, has at least one more digit and at most 15 digits in total:

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin \
    --sim-operator 310260 --sim-imsi 310260123456789
```

### SIM Toolkit

The virtual card has the menu **Virtual SIM > Info**.
With `-- -global gsm-sim.refresh-menu=on` it adds five items that send REFRESH, if the phone's terminal profile supports it:

| Menu item | REFRESH qualifier | File list |
| --- | --- | --- |
| Refresh | 01, file change notification | EF_LP and optional EF_SPN |
| Init + files | 02, initialization and file change notification | EF_LP and optional EF_SPN |
| Init | 03, initialization | None |
| Full refresh | 00, initialization and full file change notification | None |
| Reset | 04, end the card session and activate again | None |

Each of the first four items also changes files, so the phone has something to re-read:

- the first byte of EF_LP (`3F00/7F20/6F05`) toggles between 00 and 01;
- bit 0 of the EF_SPN (`3F00/7F20/6F46`) display condition byte toggles, if the file exists.

With `--sim-storage` these changes are saved, so use a disposable storage file.
After Reset an enabled PIN has to be entered again.

### Faults for reader tests

The card answers a reset with `3B1095` 3680 µs after it, plus the character time.
These properties change the answer and inject write faults; pass them after the launcher separator, for example `-- -global gsm-sim.atr=3B10`:

| Property | Effect |
| --- | --- |
| `gsm-sim.atr` | ATR as 1 to 33 hex bytes, `none` for no answer, or empty for the default |
| `gsm-sim.atr-delay-us` | Delay before the first ATR character, in µs of guest time |
| `gsm-sim.drop-record-command` | N: the Nth UPDATE RECORD is not executed and gets no reply; 0 is off |
| `gsm-sim.drop-record-response` | N: the Nth successful UPDATE RECORD is executed and saved, but gets no reply until the next reset; 0 is off |

The counters run across resets within one emulator run.

`atr` can also be changed while the emulator runs; the next activation uses the new value.
To let the phone start with a working card and break a later activation, start with `--qemu-monitor stdio` and type:

```
qom-set /machine/peripheral/SIM_CARD atr 3B10
```

### Authentication

The card answers RUN GSM ALGORITHM with the 3GPP TS 34.108 XOR test algorithm.

- `--sim-ki` sets the key: 32 hex digits.
- Default key: `000102030405060708090A0B0C0D0E0F`.

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin --sim-ki 00112233445566778899AABBCCDDEEFF
```

### PIN and PUK

| Option | Default | Notes |
|---|---|---|
| `--sim-pin1` | `0000` | Also enables PIN1. Without it PIN1 is disabled. |
| `--sim-pin2` | `0000` | |
| `--sim-puk1` | `12345678` | |
| `--sim-puk2` | `12345678` | |

PINs have 4 to 8 digits, PUKs have 8 digits.

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin --sim-pin1 1234
```

### Storage

`--sim-storage FILE` keeps the card between runs in a JSON file.

Stored:

- file contents;
- invalidation flags;
- PIN and PUK values, attempt counters, PIN1 enabled state.

Not stored, always taken from the options:

- IMSI and operator;
- Ki.

Rules:

- A missing file is created from the current options.
- An existing file wins over the PIN and PUK options.

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin --sim-storage el71-sim.json
```

File format:

```json
{
  "chv1": { "enabled": false, "pin": "0000", "attempts": 3, "puk": "12345678", "unblock_attempts": 10 },
  "chv2": { "pin": "0000", "attempts": 3, "puk": "12345678", "unblock_attempts": 10 },
  "files": {
    "3F00/7F10/6F43": { "invalidated": false, "data": "FFFF" },
    "3F00/7F10/6F3A": { "invalidated": false, "records": ["FFFF...", "..."] }
  }
}
```

- Keys under `files` are file paths from the MF.
- Transparent files have `data`, record files have `records`.
- Values are hex strings of the full file or record size, except for the files of variable size below.
- `"invalidated": true` clears status bit b1, the file is invalidated.
- `"access_when_invalidated": true` sets status bit b3: an invalidated file can still be read and updated under its usual access conditions.

EF_SMSP (`3F00/7F10/6F42`) takes 1 to 254 records of 42 bytes, one per SMS centre slot.
A record of 42 FF bytes is an empty slot.
Without this entry the card has one default SMS centre.
Service 12 in EF_SST (`3F00/7F20/6F38`) is set separately.
Other record files have a fixed number of records.

These transparent files exist only if they are listed in `files`, and their size is the size of the data:

| Path | Contents | Bytes |
| --- | --- | --- |
| `3F00/7F20/6F11` | CPHS voice message waiting flags | 1–2 |
| `3F00/7F20/6F13` | CPHS call forwarding flags | 1–2 |
| `3F00/7F20/6F14` | CPHS operator name in the GSM default alphabet, FF padding | 1–254 |
| `3F00/7F20/6F15` | CPHS customer service profile | 2–32 |
| `3F00/7F20/6F46` | Service provider name and display condition | 17 |
| `3F00/7F20/6F48` | Cell broadcast identifiers for SIM data download | 2–254, in pairs |
| `3F00/7F40/6F9F` | Orange dynamic flags: bit 0 set selects the primary line, clear the auxiliary line; DF 7F40 exists only with this file | 1 |

For example, `"3F00/7F20/6F11": { "data": "5A" }` marks voicemail waiting on line 1 and not on line 2.
The optional second byte holds the fax and data flags.

## Physical SIM

Physical SIM passthrough is available on Linux.

Install libcacard, PC/SC, and the reader driver. Linux package names:

- Arch Linux: `libcacard pcsclite ccid pcsc-tools`
- Debian/Ubuntu: `libcacard-dev pcscd libccid pcsc-tools`

Start PC/SC and list readers:

```bash
sudo systemctl enable --now pcscd.socket
pcsc_scan -r
```

Insert the SIM and use the first reader containing a card:

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin --sim reader
```

To select a reader, copy its exact name from `pcsc_scan`:

```bash
pmb887x-emu --device siemens-el71 --fullflash EL71.bin \
    --sim reader --sim-reader-name "Alcor Micro AU9540 00 00"
```

### Phone as a SIM reader

A phone running `bsp/apps/sim-reader` acts as a serial GemPC Twin reader for the PC/SC `ccid` driver.
Register it once in `/etc/reader.conf.d/phone-sim-reader`:

```
FRIENDLYNAME "Phone SIM reader"
DEVICENAME /dev/ttyUSB0
LIBPATH /usr/lib/pcsc/drivers/serial/libccidtwin.so
```

Boot the reader, restart PC/SC so that it opens the port, and use `--sim reader`:

```bash
bsp/apps/sim-reader/run.sh
sudo systemctl restart pcscd
pcsc_scan -r
pmb887x-emu --device lg-ke970 --fullflash KE970.bin --sim reader --sim-reader-name "Phone SIM reader 00 00"
```

The reader keeps the phone awake. Stop PC/SC and power the phone off before booting another program on it:

```bash
sudo systemctl stop pcscd
bsp/apps/sim-reader/sim-reader.py off
```

`sim-reader.py atr` and `sim-reader.py apdu A0A40000023F00` test the reader while PC/SC is stopped.

**APDUs are forwarded without write protection. Use a test SIM.**

Enable tracing with `--trace SIM_SLOT`.

- `has no available card`: insert the SIM before starting the emulator.
- Repeated `RST`/ATR without APDUs: the phone rejected the card.
