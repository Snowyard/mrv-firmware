# GIGA_Latency_Test — latency rig controller (GIGA R1 WiFi)

The GIGA plays the operator's tablet. It joins the Opta's Wi-Fi, listens to the same WebSocket as the HMI, switches the relay (wire a) and flags the moment a stable reading arrives (wire d). One CSV line per trial over USB.

Board: **Arduino GIGA R1** (Boards Manager → "Arduino Mbed OS Giga Boards"). No extra libraries.
Needs Opta firmware **opta-0.4.0** or later (uses the `seq` counter). Older firmware still works, using "value changed = new reading".

## Settings (top of the sketch)

| Setting | Default | Notes |
|---|---|---|
| `PIN_A` | 2 | wire a: 2N2222 base (through ~470 Ω) **and** lab computer |
| `PIN_D` | 3 | wire d: lab computer |
| `STABLE_MIN_V`, `STABLE_BAND_PCT`, `OFF_V` | 100 V, 0.5 %, 5 V | must match the Opta's `STABLE_*` settings |
| `STABLE_TIMEOUT_MS` | 5000 | no stable reading → TIMEOUT |
| `RAND_MIN_MS`–`RAND_MAX_MS` | 1000–3000 | random wait before each switch-on, picked once per trial |
| `nTrials` | 10 | change at run time with `n 300` |

## Commands (Serial Monitor, 115200, line ending **Newline**)

| Type | Does |
|---|---|
| `g` | start the run |
| `x` | abort now: wire a and d LOW |
| `n 300` | number of trials |
| `w` | live readings from the Opta on/off |
| `a` / `d` | toggle wire a / wire d by hand (idle only) |
| `s` | status: Wi-Fi, WebSocket, CH1, pins |

## One trial

1. CH1 must read below 5 V for 1 s (relay open).
2. Random 1–3 s wait.
3. **Wire a HIGH** → relay closes. Clock starts.
4. Stable = last 3 *new* readings above 100 V, within ±0.5 % of their average.
5. **Wire d HIGH**, then wire a LOW (relay opens). No stable reading in 5 s → TIMEOUT.
6. Wire d LOW after 300 ms → next trial.

## Output

Every line that isn't data starts with `#`. Data lines:

```
trial,t_a_ms,first_rise_ms,stable_ms,v_settled_V,new_readings,result
1,48211,412,1630,118.82,4,OK
2,53877,,,,0,TIMEOUT
```

| Column | Meaning |
|---|---|
| `t_a_ms` | GIGA clock when wire a went HIGH |
| `first_rise_ms` | first reading above 5 V, ms after wire a |
| `stable_ms` | stable reading received (= wire d), ms after wire a. Includes the relay delay; the lab computer's a/b/c/d edges give the exact split |
| `v_settled_V` | average of the 3 stable readings |
| `new_readings` | new meter readings seen this trial |

## Tonight's bench checks (no mains, no lab computer)

| # | Check | How | Pass |
|---|---|---|---|
| 1 | Opta ↔ GIGA link | Opta on `opta-0.4.0`. GIGA: `s`, then `w` | `Wi-Fi joined`, `WebSocket connected`; live lines ~5/s with CH1 ≈ 0 V. Reboot the Opta → GIGA reconnects by itself |
| 2 | Wire c | Opta with `#define LATENCY_TEST 1` (version ends `-test`). Opta Serial Monitor: `c` | Output D3 clicks for 1 s, its LED lights; multimeter on continuity beeps across D3's contacts |
| 3 | Wire a → relay | Relay contacts connected to **nothing**. 12 V coil supply on. GIGA: `a`, `a` | Relay clicks closed/open; continuity across contacts follows. Flyback diode + base resistor fitted first |
| 4 | Wire d | GIGA: `d`, `d` | Multimeter on pin 3: 3.3 V / 0 V |
| 5 | Dry-run loop | GIGA: `n 5`, `g` | Relay clicks once per trial, 5 `TIMEOUT` lines (no voltage), `# done: 5 trials`. Try `x` mid-run: relay opens at once |
