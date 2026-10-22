# Modbus RTU bring-up — Opta ↔ protoboard over RS-485

Firmware rev 0.2.1. The Opta is the Modbus **master**. Today's bus has two **slaves**: one QEED voltmeter (CH1) and one temperature sensor. Later, eight QEEDs, one per channel. The Opta asks one device at a time for its voltage register, puts the answer on that channel's tile, and moves to the next device. Wi-Fi, the HMI page and the JSON are unchanged.

## 0. Today's devices (already filled in)

**QEED QE-POWER-M** (from the product manual, Rev. A.1)

| Item | Value | In the code |
|---|---|---|
| Address / baud / framing | **1 / 9600 / 8N1** (defaults) | `METER_ADDR = {1,…}`, `MB_BAUD`, `MB_FRAMING` |
| DIP switches | DIP1 = **1**, DIP2 = **0** forces address 1 @ 9600 regardless of memory — use this for today | — |
| Function code | **03** only (holding registers) | `HOLDING_REGISTERS` |
| RMS voltage | 40359 → physical **358**, 32-bit float, LSW first | `REG_VOLTS = {358, …, F32, true, 1.0}` |
| Frequency | 40425 → physical **424**, same format | `REG_HZ = {424, …}` |
| RS-485 terminals | **10 = A+**, **9 = B−** (8 = common) | wire + to +, − to −; swap if no reply |
| Supply | 10–40 V DC | the 24 V supply |
| Refresh | every **50 cycles** by default ≈ 0.83 s at 60 Hz (reg 40024, adjustable) | — |

**Rookin temperature/humidity transmitter** — register table not yet confirmed (check the slip in the box or the Amazon listing images). The code assumes the most common pattern for these sensors: **function 04, register 1 = temperature × 10**. Verify with `R`.

### The address clash — do this first

Both devices almost certainly ship as **address 1**. On the same bus they would answer together and corrupt every reply. So:

1. Connect **only the temperature sensor** to the Opta. Press `s` — it should show `FOUND addr 1`.
2. Find its "device address" register in its manual (commonly 0x0100 / 256 or 0x07D0 / 2000 on these sensors).
3. Type `w 1 <that register> 2` + Enter → `OK`. Power-cycle the sensor; `s` should now show `FOUND addr 2`.
4. Now connect the QEED too. `s` should find **1 and 2**.

(The QEED's own address is register 40003 → physical 2, but it also needs a flash-save command afterwards, so it is easier to leave the QEED at 1 and move the sensor.)

## 1. Before you upload: fill in the CONFIG block

Open `Opta_Voltmeter.ino` and set the lines marked `← CHECK`. Get the values from whoever built the protoboard (or the meter's Modbus manual).

| Setting | What to put | Example |
|---|---|---|
| `MB_BAUD` | Baud rate of the protoboard | `9600` |
| `MB_FRAMING` | Data bits / parity / stop bits | `SERIAL_8N1` (8E1 is also common) |
| `METER_ADDR` | Slave address on each channel; `0` = nothing fitted | `{ 1, 0, 0, 0, 0, 0, 0, 0 }` |
| `REG_VOLTS.addr` | Register holding the voltage, 0-based | `0` (manual "40001" → 0) |
| `REG_VOLTS.table` | `HOLDING_REGISTERS` (fn 03) or `INPUT_REGISTERS` (fn 04) | `HOLDING_REGISTERS` |
| `REG_VOLTS.type` | `U16`, `S16` (1 register) or `U32`, `S32`, `F32` (2 registers) | `U16` |
| `REG_VOLTS.swap` | `true` only if the low word comes first (32-bit types) | `false` |
| `REG_VOLTS.scale` | Multiply raw by this to get volts | `0.1` if 2405 means 240.5 V; `1.0` for a float |
| `REG_HZ` | Same, for frequency; `addr = -1` to skip | `-1` |
| `TEMP_ADDR` | Temperature sensor's slave address; must differ from every meter; `0` = no sensor | `2` |
| `REG_TEMP` | Temperature register, same fields as `REG_VOLTS` | `S16`, scale `0.1` |
| `MB_GAP_MS` | Pause between bus transactions | `20` (raise if a device misses replies) |

**Don't know the register yet?** Leave the defaults, upload, and use the `r` command below. It prints the first 16 holding and input registers so you can spot which one holds the voltage.

Library: Arduino IDE → Library Manager → install **ArduinoModbus** (it pulls in ArduinoRS485).

## 2. Addresses: set them before chaining

Every device on the bus needs a **unique address**, and both devices may ship as address 1. Connect **one device at a time**, set its address (QEED → 1, temp sensor → 2) and the common baud/framing, then daisy-chain them. Two devices on the same address answer together and every reply is corrupted.

## 2b. Wiring

- Opta RS-485 terminals **A** and **B** to the protoboard's A and B. Twisted pair if you have it.
- Connect a common **GND / signal reference** between the two if the protoboard has a ground terminal.
- On a short bench lead, termination resistors are not needed. Add 120 Ω across A–B at each end of the bus for the real eight-meter chain.
- **If nothing answers, swap A and B.** Manufacturers disagree about which is which; swapping is harmless.
- Power the protoboard from its own supply; the RS-485 pair carries data only.

## 3. Test sequence (Serial Monitor at 115200, type a letter + Enter)

1. Upload. Serial Monitor shows the firmware line, `[mb] Modbus RTU master: 9600 baud…`, and the Wi-Fi AP line.
2. **`s` — scan** addresses 1–32. Expect `FOUND addr 1  raw 0x…`. Nothing found → check baud/framing, swap A/B, check the protoboard's address. (`S` scans 1–247, takes ~40 s.)
3. **`r` — register dump** of the meter; **`R`** — the same for the temperature sensor. Find the register that tracks the voltage (or temperature), set `REG_VOLTS` / `REG_TEMP` to it and re-upload.
4. **`d` — verbose.** Every poll prints `raw 0x…  → 240.5 V`. Check the decoded value against a handheld meter or the protoboard's own reading. Wrong by ×10/×100 → fix `scale`. Nonsense for a 32-bit type → toggle `swap`.
5. **`w <addr> <reg> <value>`** writes one register (used for re-addressing). **`p` — status table.** OK / miss counts per channel. A healthy link shows misses at or near 0.
6. Temperature appears in the HMI footer as **TEMP**; it shows "—" if the sensor hasn't answered for 5 s.
7. Join **EVR-Voltmeter** (password `voltmeter1`), open **http://192.168.4.1**. CH1 shows the live reading; channels with address 0 show "—".
8. **Fault test:** unplug the RS-485 pair. Within about a second CH1 goes grey (STALE), then shows the not-responding fault. Plug back in; it recovers on its own.

## 4. What the tile shows, and why

| Situation | Unit sends | Tile |
|---|---|---|
| Good reply | value | live number |
| One missed reply | nothing for that channel | keeps last value; greys to **STALE** if misses continue past 1.5 s |
| 3 misses in a row (`FAIL_LIMIT`) | `f:3` | **ADC** fault — meter not responding |
| Value above 300 V (`OVER_RANGE_V`) | `f:2` | **OVER** |
| No address on that channel | `null` | "—" |

## 5. Timing

The Opta polls one device per pass of `loop()`, then serves any waiting browser request, so the web page is never blocked for a whole sweep. At 9600 baud one poll takes roughly 20–40 ms; a dead device costs the 150 ms timeout. With eight meters, each channel refreshes a few times a second, faster than the meters update internally.

## 6. Switching back

`#define SOURCE SOURCE_ANALOG` reads I1–I8 as before; `SOURCE_SIM` gives fake numbers. Nothing else changes.
