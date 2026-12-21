# thingy91x_bridge: Connectivity Bridge for hello_dect

This is a copy of `nrf/applications/connectivity_bridge` from nRF Connect SDK
v3.4.2. It runs on the Thingy:91 X's **nRF5340** (`thingy91x/nrf5340/cpuapp`) and
replaces the factory bridge firmware.

## Port layout

- USB serial port 0 ↔ nRF91 UART0: console, logs and shell (unchanged from upstream).
- USB serial port 1 ↔ nRF91 UART1: hello_dect text messaging. When BLE is
  enabled, BLE NUS is connected to this UART as well.

## Changes from upstream

### Always active

- **The text UART keeps a fixed speed.** The options are
  `CONFIG_BRIDGE_TEXT_UART_IDX` (default 1) and `CONFIG_BRIDGE_TEXT_UART_FIXED_BAUD`
  (default y), both in `src/modules/Kconfig`. Upstream applies the USB CDC
  port's baud rate to its UART. Linux sets 9600 on a CDC port as soon as it is
  enumerated (for example after a WSL `usbipd attach`), even if no program opens
  it, so UART1 dropped to 9600 while the nRF91 stayed at 115200 and text was
  garbled. UART1 now stays at its devicetree speed (115200), so a PC or phone can
  open USB serial port 1 at any baud rate.
- **UART RX restarts while a peer is still connected.** When the UART receiver
  stops on its own (error, buffer shortage, nRF91 reset glitch), upstream
  suspends the UART in the `UART_RX_DISABLED` handler and only revives it when
  the subscriber count goes 0 → 1. A peer that stayed connected was left with a
  dead UART in both directions. `src/modules/uart_handler.c` now re-enables RX
  whenever subscribers remain.
- **MCUboot is version 3** (`sysbuild/mcuboot/boards/thingy91x_nrf5340_cpuapp.conf`,
  `CONFIG_FW_INFO_FIRMWARE_VERSION`; upstream uses 2). On the Thingy:91 X units
  used here, the nRF5340's secure bootloader (NSIB) monotonic counter is at
  version 3, and NSIB rejects older MCUboot images.

### BLE (off by default: `CONFIG_BRIDGE_BLE_ENABLE=n` in `boards/thingy91x_nrf5340_cpuapp.conf`)

To use BLE, set `CONFIG_BRIDGE_BLE_ENABLE=y` in that file. The BT stack options
there are left in place so this is the only change needed. When enabled:

- **BLE NUS is routed to the text UART** (`CONFIG_BRIDGE_BLE_UART_IDX`, which
  defaults to `CONFIG_BRIDGE_TEXT_UART_IDX`) instead of UART0. The stock bridge
  hard-codes UART0, the nRF91 console, so a phone would get every log line.
- **BLE is on from boot:** `CONFIG_BRIDGE_BLE_ALWAYS_ON` defaults to y. You don't
  need to set `BLE_ENABLED=1` in `Config.txt` on the USB drive.
- **The RF front end is enabled when BLE is always on.** Upstream only enables
  the short-range RF front end (P0.18) when BLE is turned on at runtime from
  `Config.txt`, not in the always-on path. `bt_ready()` now enables it in both
  cases.
- **Each BLE write is terminated with a newline**
  (`CONFIG_BRIDGE_BLE_RX_APPEND_NEWLINE`, default y). If the phone's write does
  not end in CR or LF, the bridge adds an LF. Phone UART apps send each message
  as one write without a line ending, and hello_dect splits messages at line
  endings.
- **Long BLE writes are copied correctly.** Upstream `bt_receive_cb()` never
  advanced its source pointer, so a write longer than one RX block (MTU − 3)
  would repeat its first chunk.
- **The BLE name is "Thingy:91 X DECT".** `Config.txt` `BLE_NAME` can still
  change it. Every Thingy uses the same name, so set `BLE_NAME` per device if
  you use several at once.

The BLE link has no encryption or authentication, the same as upstream.

## Build and flash

```
west build -p -b thingy91x/nrf5340/cpuapp -d build_bridge thingy91x_bridge
```

1. Set the Thingy:91 X switch **SW2 to nRF53**.
2. Run `west flash -d build_bridge --dev-id <probe SN>` through the external
   probe. On a factory-provisioned Thingy this stops with an error at
   `app_provision.hex` ("UICR data ... cannot be overwritten"). The existing
   provisioning matches this build apart from the NSIB counter, so this is
   harmless, but the bridge application itself comes after that step. Flash it
   on its own:
   `west flash -d build_bridge --domain thingy91x_bridge --dev-id <probe SN>`
3. Set SW2 back to **nRF91** afterwards.

The Thingy's USB serial ports disappear while the nRF5340 is being programmed;
under WSL, re-attach the device with `usbipd`. To go back to the factory
bridge, program Nordic's precompiled Thingy:91 X connectivity bridge firmware
(or a flash backup taken before the first flash).

USB serial port 0 (the console) still follows the PC's baud setting, as
upstream does, so open it at 115200.
