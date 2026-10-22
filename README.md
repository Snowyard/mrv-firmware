# Multichannel Remote Voltmeter (MRV) — firmware

ELEC 491 Capstone · Team KW-208 · client: Elk Valley Resources (Glencore). **Private — client confidential.**

| Folder | What it is | Status |
|---|---|---|
| `Opta_Voltmeter/` | Arduino Opta firmware: own Wi-Fi AP, serves the HMI, Modbus RTU master on RS-485 (QEED QE-POWER-M meters + temperature sensor). Also analog and simulator modes. | **Current** — start here; see `MODBUS_BRINGUP.md` |
| `Opta_Voltmeter_WS/` | Same as `Opta_Voltmeter/` plus WebSocket push to up to 5 viewers (firmware 0.3.0). | **Testing** — see its README |
| `archive/ESP32_Prototype/` | September proof-of-concept on an ESP32 dev board: Wi-Fi + HMI + WebSocket, simulated data only. | Archived — reference only |

Board: Arduino Opta (Boards Manager → "Arduino Mbed OS Opta Boards"). Library: ArduinoModbus.
