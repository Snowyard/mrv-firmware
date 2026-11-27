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

## Saving a run to CSV (`tools/giga_log.py`)

Close the Serial Monitor, then in Terminal:

```
cd ~/Desktop/"CAPSTONE PROJECT"/firmware/tools
python3 giga_log.py run1.csv 300
```

It finds the GIGA, sends `n 300` and `g`, and saves two files as the data arrives: **`run1.csv`** (the continuous stream, which also scrolls in the Terminal) and **`run1_trials.csv`** (one summary per trial). It stops at `# done`. **Ctrl+C sends `x` first**, so the relay opens, then exits; trials already logged are kept. It won't overwrite an existing file. Needs `pip3 install pyserial` (already installed for `mrv_log.py`).

## One trial

1. CH1 must read below 5 V for 1 s (relay open).
2. Random 1–3 s wait.
3. **Wire a HIGH** → relay closes. Clock starts.
4. Stable = last 3 *new* readings above 100 V, within ±0.5 % of their average.
5. **Wire d HIGH**, then wire a LOW (relay opens). No stable reading in 5 s → TIMEOUT.
6. Wire d LOW after 300 ms → next trial.

## Output (v1.2): continuous stream + trial summaries

While a run is going, the GIGA prints **one line per reading it receives** from the Opta, plus **one line at the exact moment wire a or wire d switches**:

```
time_s,trial,a,d,ch1_V,seq,new_reading,event
3.000,1,1,0,119.9,503,1,
4.600,1,1,1,120.1,505,0,d_on
```

| Column | Meaning |
|---|---|
| `time_s` | seconds since `g` (GIGA clock, ms resolution) |
| `trial` | trial number |
| `a`, `d` | wire states at that moment (1 = HIGH) |
| `ch1_V`, `seq` | CH1 reading and the Opta's new-reading counter (blank voltage = no reading) |
| `new_reading` | 1 = a new meter reading, 0 = the same reading sent again |
| `event` | `a_on`, `a_off`, `d_on`, `d_off` at the instant a wire switches; blank for readings |

Each trial also prints one summary line starting `# TRIAL` (header `# TRIALHDR`): `trial,a_high_ms,a_low_ms,d_high_ms,d_low_ms,first_rise_ms,stable_ms,v_settled_V,new_readings,result`. Wire times are GIGA clock (ms); `first_rise_ms` and `stable_ms` are ms after wire a went HIGH. Blank = didn't happen (e.g. wire d on a TIMEOUT).

## Saving a run to CSV (`tools/giga_log.py`)

Close the Serial Monitor, then in Terminal:

```
cd ~/Desktop/"CAPSTONE PROJECT"/firmware/tools
python3 giga_log.py run1.csv 300
```

It finds the GIGA, sends `n 300` and `g`, and saves two files as the data arrives: **`run1.csv`** (the continuous stream, which also scrolls in the Terminal) and **`run1_trials.csv`** (one summary per trial). It stops at `# done`. **Ctrl+C sends `x` first**, so the relay opens, then exits; trials already logged are kept. It won't overwrite an existing file. Needs `pip3 install pyserial` (already installed for `mrv_log.py`).

## One trial

1. CH1 must read below 5 V for 1 s (relay open).
2. Random 1–3 s wait.
3. **Wire a HIGH** → relay closes. Clock starts.
4. Stable = last 3 *new* readings above 100 V, within ±0.5 % of their average.
5. **Wire d HIGH**, then wire a LOW (relay opens). No stable reading in 5 s → TIMEOUT.
6. Wire d LOW after 300 ms → next trial.

## Output

Every line that isn't data starts with `#`. One data line per trial, printed when the trial ends (after wire d goes back LOW):

```
trial,a_high_ms,a_low_ms,d_high_ms,d_low_ms,first_rise_ms,stable_ms,v_settled_V,new_readings,result
1,48211,49841,49841,50141,412,1630,118.82,4,OK
2,53877,58878,,,,,,0,TIMEOUT
```

| Column | Meaning |
|---|---|
| `a_high_ms` / `a_low_ms` | GIGA clock when wire a went HIGH (relay on) / LOW (relay off) |
| `d_high_ms` / `d_low_ms` | GIGA clock when wire d went HIGH (stable reading received) / LOW. Blank on a TIMEOUT |
| `first_rise_ms` | first reading above 5 V, ms after wire a HIGH |
| `stable_ms` | stable reading received, ms after wire a HIGH (= d_high − a_high, measured at the message). Includes the relay delay; the WT5000 gives the true "voltage on" moment (wire b) |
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
