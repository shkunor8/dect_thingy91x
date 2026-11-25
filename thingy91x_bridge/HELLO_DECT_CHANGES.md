# thingy91x_bridge: Connectivity Bridge for hello_dect

This is a copy of `nrf/applications/connectivity_bridge` from nRF Connect SDK
v3.4.2. It runs on the Thingy:91 X's **nRF5340** (`thingy91x/nrf5340/cpuapp`) and
replaces the factory bridge firmware.

## Changes from upstream

- **BLE NUS is routed to UART1 instead of UART0.** The new Kconfig option is
  `CONFIG_BRIDGE_BLE_UART_IDX` (in `src/modules/Kconfig`, default 1). It is used in
  `src/modules/ble_handler.c` and `src/modules/uart_handler.c`. The stock bridge
  hard-codes UART0, which is the nRF91 console, so a phone would get every log line.
  With UART1 the layout is:
  - USB serial port 0 ↔ nRF91 UART0: console, logs and shell (unchanged).
  - USB serial port 1 ↔ nRF91 UART1 ↔ BLE NUS: hello_dect text messaging.
- **BLE is on from boot:** `CONFIG_BRIDGE_BLE_ALWAYS_ON=y`. You no longer need to
  set `BLE_ENABLED=1` in `Config.txt` on the USB drive.
- **The RF front end is enabled when BLE is always on.** Upstream only enables the
  short-range RF front end (P0.18) when BLE is turned on at runtime from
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
- **UART RX restarts while a peer is still connected.** When the UART
  receiver stops on its own (error, buffer shortage, nRF91 reset glitch),
  upstream suspends the UART in the `UART_RX_DISABLED` handler and only revives
  it when the subscriber count goes 0 → 1. A BLE phone that stays connected was
  left with a dead UART1 in both directions. `src/modules/uart_handler.c` now
  re-enables RX whenever subscribers remain.
- **The BLE-bridged UART keeps a fixed speed**
  (`CONFIG_BRIDGE_BLE_UART_FIXED_BAUD`, default y). Upstream applies the USB
  CDC port's baud rate to its UART. Linux sets 9600 on a CDC port as soon as
  it is enumerated (for example after a WSL `usbipd attach`), even if no
  program opens it, so UART1 dropped to 9600 while the nRF91 stayed at 115200
  and BLE text was garbled both ways. UART1 now stays at its devicetree speed
  (115200), and baud settings on USB serial port 1 are ignored, which makes
  no difference for a virtual port.
- **The BLE name is "Thingy:91 X DECT".** `Config.txt` `BLE_NAME` can still
  change it.

The BLE link has no encryption or authentication, the same as upstream.

## Build and flash

```
west build -p -b thingy91x/nrf5340/cpuapp -d build_bridge thingy91x_bridge
```

1. Set the Thingy:91 X switch **SW2 to nRF53**.
2. Run `west flash -d build_bridge --dev-id <probe SN>` through the external probe.
3. Set SW2 back to **nRF91** afterwards.

The Thingy's USB serial ports disappear while the nRF5340 is being programmed.
To go back to the factory bridge, program Nordic's precompiled Thingy:91 X
connectivity bridge firmware.

Both USB serial port 1 and BLE NUS use the nRF5340's UART1, fixed at 115200 to
match hello_dect's nRF91 overlay. The baud rate a PC selects on USB serial port
1 is ignored. USB serial port 0 (the console) still follows the PC's setting,
as upstream does, so open it at 115200.
