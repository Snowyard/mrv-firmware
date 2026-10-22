# Opta_Voltmeter_WS — WebSocket version (firmware 0.3.0)

Same as `../Opta_Voltmeter/` (Modbus QEED + XY-MD02, serial commands, plot mode) **plus** WebSocket push to up to 5 viewers. Wiring and Modbus bring-up: see `../Opta_Voltmeter/MODBUS_BRINGUP.md`.

## Test

The Opta now pushes readings to every connected viewer over a WebSocket (`ws://192.168.4.1/ws`), 5 times a second, up to **5 viewers**. Nothing to install — it's built into the sketch, and the page is already updated (`index_html.h`).

Test:
1. Upload, open http://192.168.4.1. The header pill should read **LIVE · WS · 5.0 Hz** (LIVE · HTTP means it fell back to polling).
2. Serial Monitor shows `[ws] viewer 1 connected, 1/5 connected`. Open the page on 2–5 phones/laptops; each one adds a line. `p` shows the count.
3. A 6th viewer is refused (`already 5 connected`); its page keeps retrying.
4. Close a tab or walk out of range → `[ws] viewer N dropped (...)` within a few seconds; the slot frees up.
5. The "Reset min/max" button now arrives as `[ws] cmd from viewer N: {"cmd":"reset_minmax"}`.

`GET /data` still works as a fallback and for debugging (`http://192.168.4.1/data` in a browser shows the raw JSON).
