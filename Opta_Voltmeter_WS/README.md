# Opta_Voltmeter_WS — WebSocket version (firmware 0.4.0)

Same as `../Opta_Voltmeter/` (Modbus QEED + XY-MD02, serial commands, plot mode) **plus** WebSocket push to up to 5 viewers. Wiring and Modbus bring-up: see `../Opta_Voltmeter/MODBUS_BRINGUP.md`.

## Test

The Opta pushes readings to every connected viewer over a WebSocket (`ws://192.168.4.1/ws`) the moment a meter has a new reading, and at least 5 times a second, up to **5 viewers**. Nothing to install — it's built into the sketch, and the page is already updated (`index_html.h`).

Test:
1. Upload, open http://192.168.4.1. The header pill should read **LIVE · WS · 5.0 Hz** (LIVE · HTTP means it fell back to polling).
2. Serial Monitor shows `[ws] viewer 1 connected, 1/5 connected`. Open the page on 2–5 phones/laptops; each one adds a line. `p` shows the count.
3. A 6th viewer is refused (`already 5 connected`); its page keeps retrying.
4. Close a tab or walk out of range → `[ws] viewer N dropped (...)` within a few seconds; the slot frees up.
5. The "Reset min/max" button now arrives as `[ws] cmd from viewer N: {"cmd":"reset_minmax"}`.

`GET /data` still works as a fallback and for debugging (`http://192.168.4.1/data` in a browser shows the raw JSON).

## What changed in 0.4.0

- **Push on new reading.** WebSocket updates go out as soon as a meter produces a new value (at most every 20 ms), instead of only on the 200 ms timer. Removes up to 200 ms of display delay. The 200 ms push stays as a heartbeat.
- **`seq` in every message.** Counts new CH1 readings since boot, so a client (the GIGA) can tell a new reading from a repeat. The HMI pages ignore it.
- **`QEED_WINDOW_CYCLES`** (top of the sketch). If not 0, the Opta writes this measurement window to every meter at boot (the meter forgets `w 1 23 …` when it loses power). 12 = new reading every 0.2 s. Default 0 = leave the meter alone.
- **Latency-test build** (below). Off by default.

## Latency-test build (`#define LATENCY_TEST 1`)

One switch at the top of the sketch. With it at **1**, the version line reads `opta-0.4.0-test` and the Opta:

- **Drives wire c.** Relay output **D3** (front output 4, setting `TEST_C_PIN`) closes the moment CH1 is stable and opens when CH1 drops below 5 V. The contacts must switch the lab computer's own low-voltage logic signal, never mains. The LED next to it mirrors it.
- **Uses the shared stable rule:** the last 3 *new* CH1 readings all above 100 V and within ±0.5% of their own average. The GIGA program uses the same rule. Prints `[test] stable t=… ms V=… seq=… wire c CLOSED` and `[test] off … wire c OPEN`.
- **Fast poll** (`TEST_FAST_POLL`): skips the frequency and temperature reads so CH1 is read about every 40 ms. Set it to `false` to test with the product's normal polling.
- **`c` command:** closes wire c for 1 s, to check the wiring to the lab computer without any mains connected.

Set it back to **0** before handing the unit over. Check the first Serial Monitor line: `opta-0.4.0` = product, `opta-0.4.0-test` = test build.


## Watching the voltage stabilise (Serial Plotter, `B`)

Added in 0.3.1, for the latency test bench. It plots the CH1 voltage, zoomed in around its settled value, with the ±0.5% band (the latency-test rule) as two flat lines.

1. Apply the test voltage and let it settle for a few seconds.
2. Serial Monitor (115200): type `B` + Enter. It takes the current CH1 reading as the settled value and prints it with the band, e.g. `settled value 120.12 V, band ±0.60 V`. Or type `B 120.12` to set it yourself.
3. Close the Serial Monitor, open **Tools > Serial Plotter**.
4. Switch the voltage off and on. The `CH1_V` trace sits pinned at the bottom while the voltage is off or still rising, then climbs and settles between `Upper_band` and `Lower_band`. The moment it enters and stays between the lines is "stable".
5. Type `B` again to turn it off.

The plot is zoomed to settled ± 5 × band (117–123 V at 120 V) so the band stays visible; readings below that show at the bottom edge. 10 points per second; flat steps are the meter holding its last reading between updates. `G` still gives the full 0–120 V view.

## Voltage + time printout (Serial Monitor, `T`, updated in 0.3.6)

Type `T` + Enter. Every new CH1 reading prints with the time since you typed `T`:

```
    time        CH1
   0.000 s      0.02 V
   0.831 s    119.87 V
```

A line prints for every new meter reading, and at least once a second if the value hasn't changed. `T` again = off; typing `T` again later restarts the clock at 0.

## Simple bench page (CH1 + temperature)

`http://192.168.4.1/simple` shows only CH1 (QEED voltage + frequency) and the XY-MD02 temperature, large, each with a 2-minute trend graph and min/max, plus the temperature change over the last 60 s — made for heat/cool tests. Same WebSocket feed, same STALE / LINK LOST rules. The full 8-channel view stays at `http://192.168.4.1/`.

Source: `../Remote Voltmeter HMI - Simple (CH1 + Temp).html`. After editing it, regenerate the header:
`python3 tools/make_index_h.py "../Remote Voltmeter HMI - Simple (CH1 + Temp).html" simple_html.h SIMPLE_HTML_GZ`

## Pages currently hosted (no graphs)

For now the Opta serves the **no-graph** versions of both pages:

| URL | Built from |
|---|---|
| `http://192.168.4.1/` | `../Remote Voltmeter HMI v0.3 - No Graph.html` → `index_html.h` |
| `http://192.168.4.1/simple` | `../Remote Voltmeter HMI - Simple (CH1 + Temp) - No Graph.html` → `simple_html.h` |

To switch back to the versions with graphs, regenerate from the graph files and re-upload:
```
python3 tools/make_index_h.py "../Remote Voltmeter HMI v0.3.html" index_html.h INDEX_HTML_GZ
python3 tools/make_index_h.py "../Remote Voltmeter HMI - Simple (CH1 + Temp).html" simple_html.h SIMPLE_HTML_GZ
```
