# Hello DECT NR+ text messaging demo (Thingy:91 X + nRF9151 DK)

This demo lets a phone exchange text messages over **DECT NR+**. Each phone is
plugged into a **Nordic Thingy:91 X** with a USB-C cable. The Thingy relays
text over DECT NR+ to an **nRF9151 DK**, which you can type replies on from a
PC.

```
 Android phone ──USB──► Thingy:91 X (PT) ──DECT NR+──► nRF9151 DK (FT) ◄──USB── PC terminal
 Android phone ──USB──► Thingy:91 X (PT) ──DECT NR+──┘
```

- The **nRF9151 DK** is the **FT** (Fixed Terminal). It creates the DECT NR+
  network.
- Each **Thingy:91 X** is a **PT** (Portable Terminal). It joins the FT's
  network automatically.
- Text goes over a separate serial port. The console (logs and shell) stays
  available for debugging on every device.

The project started from the nRF Connect SDK (NCS) v3.4.2 `hello_dect` sample.
`README.rst` is that sample's original documentation. This file describes the
demo built on top of it.

## How it works

| Device | Console (logs, shell) | Text port |
|---|---|---|
| Thingy:91 X (PT) | USB serial port 0 | USB serial port 1 |
| nRF9151 DK (FT) | VCOM0 | VCOM1 |

- Each line you type on a text port (ended by Enter, CR or LF) is sent as one
  DECT NR+ message.
- Received messages are printed as `<sender-id> text`. The sender ID is the
  sending device's 32-bit DECT NR+ "long RD ID", in hex. Each device picks a
  random ID on first boot.
- **On a PT**, everything you type goes to the FT.
- **On the FT**, what you type goes to the PT that last sent the FT a message.
  If no PT has sent one yet, it goes to the PT the FT found by name (mDNS).
  With several PTs connected, this means the FT effectively answers one PT at a
  time. The `multicast` branch adds `@<id>`, `@all` and `/who` addressing (see
  [Branches](#branches)).
- If a device isn't connected yet, it writes `! not connected` (or
  `! peer not found yet`) back to the text port.

Inside the Thingy:91 X, the **nRF9151** runs the DECT NR+ application and the
**nRF5340** is the USB bridge. This repo includes a customized bridge for the
nRF5340 (`thingy91x_bridge/`). It keeps the text port at a fixed 115200 baud, so
the phone app's baud setting doesn't matter, and restarts the bridge's UART if
it stops. BLE is compiled out by default; see
[`thingy91x_bridge/HELLO_DECT_CHANGES.md`](thingy91x_bridge/HELLO_DECT_CHANGES.md).

## What you need

### Hardware
- **1 × nRF9151 DK** as the FT.
- **1 or more × Nordic Thingy:91 X** as PTs.
- **An external SWD debug probe** for each Thingy you set up. A second nRF9151
  DK works: connect its **Debug out** connector to the Thingy's 10-pin **P8**
  connector with a 10-pin SWD cable. The Thingy's DECT NR+ modem firmware and
  first-time setup can only be programmed this way, not over the Thingy's USB.
- **An Android phone** with USB OTG, and a USB-C cable to the Thingy. iPhones
  don't let apps open USB serial devices.

### Software
- **nRF Connect SDK v3.4.2**, installed with its toolchain: `west`, `nrfutil`
  with the `device` command, and the Zephyr SDK. For example, install it with
  nRF Connect for VS Code or `nrfutil sdk-manager`.
- **DECT NR+ modem firmware** for nRF91x1, MAC version: `mfw-nr+_nrf91x1_2.x.x`.
  Nordic distributes it on request through Nordic Sales (see the "DECT NR+
  Firmware Binaries" section of the nRF9151 or Thingy:91 X download page). The
  standard LTE modem firmware won't work: the application fails at modem
  initialization.
- **A USB serial terminal app** on the phone, for example "Serial USB
  Terminal" by Kai Morich.
- **A serial terminal on the PC** for the DK's text port (any terminal, at
  115200 baud).

## Setup

Run all `west` commands from the NCS workspace (for example `~/ncs/v3.4.2`), with
the toolchain environment active. The repository path is shown as
`<path-to-hello_dect>`. Find probe serial numbers with `nrfutil device list`.

### 1. Program the DECT NR+ modem firmware (every board)

Each nRF9151, both the DK and each Thingy, needs the DECT NR+ modem firmware once:

```
nrfutil device program --firmware mfw-nr+_nrf91x1_<version>.zip \
    --serial-number <probe SN> --traits jlink --family nrf91
```

- **nRF9151 DK:** use the DK's own serial number, with nothing connected to its
  Debug out connector.
- **Thingy:91 X:** use the probe DK's serial number, with the probe connected
  to the Thingy's P8 and the Thingy's **SW2 switch set to nRF91**. While a
  board is connected to its Debug out connector, a DK programs that board
  instead of its own chip.

### 2. The FT: nRF9151 DK

```
west build -p -b nrf9151dk/nrf9151/ns -d build_ft <path-to-hello_dect> -- \
    -DEXTRA_CONF_FILE="ft.conf;shell.conf"
west flash -d build_ft --dev-id <DK SN>
```

### 3. The PTs: each Thingy:91 X

Each Thingy needs two images: the **bridge** on its nRF5340, and the **PT
application** on its nRF9151. Both are programmed through the probe. Use the
Thingy's **SW2** switch to choose which chip the probe reaches.

> **Tip:** before overwriting the factory firmware, back it up, for example
> `nrfutil device dump-to-file --serial-number <probe SN> --code --uicr backup_nrf91.hex`
> (and `--core Application` / `--core Network` for the nRF5340, with SW2 on nRF53).

**3a. Bridge (nRF5340): set SW2 to nRF53**

```
west build -p -b thingy91x/nrf5340/cpuapp -d build_bridge <path-to-hello_dect>/thingy91x_bridge
west flash -d build_bridge --dev-id <probe SN>
west flash -d build_bridge --domain thingy91x_bridge --dev-id <probe SN>
```

The first `west flash` stops with *"The firmware to program contains UICR data,
but your device already has data there…"*. That's expected on factory
Thingys: the bootloader data is already provisioned. The second command then
flashes the bridge application itself, which comes after that step. The
Thingy's USB disconnects while the nRF5340 is being programmed.

**3b. PT application (nRF9151): set SW2 to nRF91**

```
west build -p -b thingy91x/nrf9151/ns -d build_pt <path-to-hello_dect> -- \
    -DEXTRA_CONF_FILE="pt.conf;shell.conf"
west flash -d build_pt --dev-id <probe SN>
nrfutil device reset --serial-number <probe SN>
```

The same "UICR data" error appears at the last step and is harmless here too:
all the application images are already written by then. The reset starts the
new firmware.

**3c. Check stored settings (only on a Thingy that ran other DECT firmware)**

The DECT NR+ driver saves its settings, including the device role (FT or PT)
and the network ID, in flash on first boot. Saved settings override the build
configuration. If a Thingy ever ran a different DECT NR+ build, or was an FT,
open its console (USB serial port 0, 115200) and run:

```
dect sett -r        # should show "Device type: PT" and "Network ID: 0x12345678"
dect sett --reset   # if not: reset to this build's defaults, then reset the board
```

The `shell.conf` build is needed for the `dect` shell commands.

## Using the demo

1. Power the FT DK, then the Thingys. The FT takes about 25 s to scan for a
   free channel and start its network. Each PT then joins within a few
   seconds. On the Thingy, the LED turns red while connected.
2. **PC → FT:** open the DK's **VCOM1** at 115200. On Linux it's the `vcom: 1`
   port that `nrfutil device list` shows for the DK. Lines you type go to the PT
   (see [How it works](#how-it-works)).
3. **Phone → PT:** plug the phone into the Thingy and open the **second** of the
   Thingy's two serial ports in the terminal app. The first one is the console.
   The baud rate setting doesn't matter. Text you send appears on the FT as
   `<pt-id> text`, and the FT's replies appear on the phone as `<ft-id> text`.

Messages from the FT to a PT take about 1.5–2 s to arrive, because the FT can
only reach a PT at that PT's next scheduled receive slot. Messages from a PT to
the FT arrive in about 0.1 s.

## Configuration

| Option | Default | Meaning |
|---|---|---|
| `CONFIG_HELLO_DECT_TEXT` | y | Text messaging on the `hello-dect-text-uart` UART (UART1) |
| `CONFIG_HELLO_DECT_TEXT_MAX_LEN` | 200 | Longer lines are split into several messages |
| `CONFIG_HELLO_DECT_DEMO_MESSAGES` | n (set in `prj.conf`) | The original sample's "Hello DECT NR+ … Message #N" every 30 s, console only |
| `CONFIG_HELLO_DECT_IMU` | n | Stream BMI270 accelerometer/gyro data from Thingy PTs to the FT (see `src/imu_packet.h`) |
| `CONFIG_DECT_DEFAULT_NW_ID` | 0x12345678 | DECT NR+ network ID; all devices must match |
| `CONFIG_BRIDGE_BLE_ENABLE` (bridge) | n | BLE NUS on the Thingy's nRF5340, connected to the same text port |

## Troubleshooting

- **Nothing on the text port / garbled text:**
  - Make sure you opened the *second* port, not the console.
  - On the DK, open VCOM1 at 115200.
  - Serial port numbers change when devices are replugged, so check
    `nrfutil device list`.
- **`west flash` programs the wrong chip:**
  - A DK with a board on its Debug out connector programs *that* board, not its
    own nRF9151.
  - On the Thingy, SW2 picks nRF91 or nRF53.
- **A PT never joins:**
  - Check the modem firmware: the console should show `nRF91 DECT NR+ initialized`.
  - Check stored settings: run `dect sett -r` (step 3c).
  - Check the network ID matches the FT's.
- **A device stops responding:** the default builds halt on a fatal error
  (`CONFIG_RESET_ON_FATAL_ERROR=n` in `prj.conf`) so that the error stays
  visible in the console. For use away from a PC, set it to `y` so the device
  reboots instead.
- **Linux/WSL:**
  - Serial ports need `dialout` group membership, or a udev rule for USB vendor
    IDs `1915` (Nordic) and `1366` (SEGGER).
  - Under WSL, attach USB devices with `usbipd attach --wsl --busid <id>`, and
    attach the Thingy again after each nRF5340 reflash.

## Branches

- **`main`:** the demo as described above.
- **`multicast`:** EXPERIMENTAL, adds addressing within the cluster. A PT can send to the FT
  or to a specific PT (`@<id> text`). The FT can send to one, several, or all
  PTs (`@<id>,<id> text`, `@all text`; plain text goes to all). `/who` lists the
  connected devices. It uses a new text packet format (version 2), so all
  devices must run the same branch.
