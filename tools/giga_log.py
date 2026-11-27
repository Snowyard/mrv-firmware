#!/usr/bin/env python3
"""
giga_log.py - run the GIGA latency test from Terminal and save every trial to a CSV file.

Needs GIGA_Latency_Test v1.2 or later on the GIGA, and pyserial:   pip3 install pyserial

Usage (close the Arduino Serial Monitor first, only one program can use the port):
    python3 giga_log.py run1.csv 300                        # 300 trials, finds the GIGA by itself
    python3 giga_log.py run1.csv 300 /dev/cu.usbmodem1101   # choose the port too

What it does
    1. Finds the GIGA (it answers "h" with "# commands:"; an Opta on another port is skipped).
    2. Sends "n 300" and "g" for you.
    3. Saves two files as the data arrives (nothing lost if the cable is pulled):
         run1.csv         the continuous stream: every reading + every wire switch
                          time_s,trial,a,d,ch1_V,seq,new_reading,event
         run1_trials.csv  one summary line per trial (wire times, stable time, result)
       The stream also scrolls in the Terminal. Other '#' lines are shown on screen only.
    4. Stops by itself at "# done" (or if the GIGA aborts the run).
       Ctrl+C sends "x" first, so the relay opens immediately, then exits.

It won't overwrite existing files: pick a new name for each run.
"""
import glob
import os
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is not installed. Run:  pip3 install pyserial")

BAUD = 115200
SILENT_WARN_S = 30          # warn if the GIGA says nothing for this long during a run


def readlines(ser, seconds):
    """Read lines for up to `seconds`, return them (stripped)."""
    out, end = [], time.time() + seconds
    while time.time() < end:
        raw = ser.readline()
        if raw:
            out.append(raw.decode(errors="replace").strip())
    return out


def send(ser, cmd):
    ser.write((cmd + "\n").encode())
    ser.flush()


def find_giga():
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*") + glob.glob("COM[0-9]*"))
    if not ports:
        sys.exit("No board found. Plug the GIGA in, or give the port, e.g.  python3 giga_log.py run1.csv 300 /dev/cu.usbmodem1101")
    for p in ports:
        try:
            s = serial.Serial(p, BAUD, timeout=0.2)
        except serial.SerialException as e:
            print(f"  {p}: can't open ({e}). Is the Serial Monitor open?")
            continue
        time.sleep(0.8)
        s.reset_input_buffer()
        send(s, "h")
        lines = readlines(s, 1.5)
        s.close()
        if any(l.startswith("# commands:") for l in lines):
            return p
        print(f"  {p}: not the GIGA, skipped")
    sys.exit("Couldn't find the GIGA. Check it's running GIGA_Latency_Test and the Serial Monitor is closed,\n"
             "or give the port as the 3rd argument.")


def main():
    if len(sys.argv) < 2:
        sys.exit("Usage: python3 giga_log.py run1.csv 300 [port]")
    out = sys.argv[1]
    trials = int(sys.argv[2]) if len(sys.argv) > 2 else 10
    base, ext = os.path.splitext(out)
    out_trials = base + "_trials" + (ext or ".csv")
    for f_ in (out, out_trials):
        if os.path.exists(f_):
            sys.exit(f"{f_} already exists. Pick a new name so you don't lose an earlier run.")
    port = sys.argv[3] if len(sys.argv) > 3 else find_giga()

    try:
        ser = serial.Serial(port, BAUD, timeout=0.5)
    except serial.SerialException as e:
        sys.exit(f"Could not open {port}: {e}\nIs the Arduino Serial Monitor still open? Close it and try again.")
    time.sleep(0.8)
    ser.reset_input_buffer()

    # Make sure nothing is running, then set the trial count.
    send(ser, "x")
    readlines(ser, 0.5)
    send(ser, f"n {trials}")
    if not any(l.startswith("# trials =") for l in readlines(ser, 1.5)):
        sys.exit("The GIGA didn't accept the trial count. Check it is running GIGA_Latency_Test v1.2.")

    # Start the run and wait for the CSV header.
    send(ser, "g")
    header = trials_header = None
    deadline = time.time() + 3
    while time.time() < deadline and header is None:          # one line at a time: stream lines after
        l = ser.readline().decode(errors="replace").strip()   # the header must stay unread for the loop below
        if l.startswith("# TRIALHDR "):
            trials_header = l[len("# TRIALHDR "):]
        elif l.startswith("#"):
            print(l)
            if "not connected to the Opta" in l or "already running" in l:
                sys.exit("Run not started. Fix the link to the Opta (type s in the Serial Monitor) and try again.")
        elif l.startswith("time_s,"):
            header = l
    if not header or not trials_header:
        sys.exit("The GIGA didn't start the run (no stream header). Check it is running GIGA_Latency_Test v1.2.")

    tcols = trials_header.split(",")
    i_stable = tcols.index("stable_ms") if "stable_ms" in tcols else None
    rows = summaries = ok = timeouts = 0
    print(f"Logging {trials} trials from {port}")
    print(f"  stream  -> {out}\n  trials  -> {out_trials}\n  (Ctrl+C = abort, relay opens)\n")
    print("    time    trial   a  d    CH1")
    with open(out, "w", newline="") as f, open(out_trials, "w", newline="") as ft:
        f.write(header + "\n"); f.flush()
        ft.write(trials_header + "\n"); ft.flush()
        last_line = time.time()
        try:
            while True:
                raw = ser.readline()
                if not raw:
                    if time.time() - last_line > SILENT_WARN_S:
                        print(f"# (no output from the GIGA for {SILENT_WARN_S} s - still waiting, Ctrl+C to stop)")
                        last_line = time.time()
                    continue
                last_line = time.time()
                l = raw.decode(errors="replace").strip()
                if not l:
                    continue
                if l.startswith("# TRIAL "):                      # per-trial summary → _trials.csv
                    row = l[len("# TRIAL "):]
                    ft.write(row + "\n"); ft.flush()
                    summaries += 1
                    v = row.split(",")
                    result = v[-1]
                    ok += result == "OK"; timeouts += result == "TIMEOUT"
                    st = v[i_stable] if i_stable is not None and i_stable < len(v) and v[i_stable] else "-"
                    print(f"  ---- trial {v[0]}/{trials}  {result}  stable {st} ms after wire a ----")
                    continue
                if l.startswith("#"):
                    print(l)
                    if l.startswith("# done") or l.startswith("# run aborted"):
                        break
                    continue
                if not l[0].isdigit():
                    continue                                    # anything unexpected stays out of the files
                f.write(l + "\n"); f.flush()                    # stream line → main CSV
                rows += 1
                v = l.split(",")
                if len(v) >= 8:
                    t, tr, a_, d_, ch, seq, new, ev = v[:8]
                    if ev:
                        print(f"{t:>9} s  {tr:>4}   >>> wire {ev[0]} {'ON' if ev.endswith('on') else 'OFF'}")
                    else:
                        print(f"{t:>9} s  {tr:>4}    {a_}  {d_}  {(ch + ' V') if ch else '--':>8}{'  new' if new == '1' else ''}")
        except KeyboardInterrupt:
            print("\nCtrl+C: sending x (relay opens)")
            try:
                send(ser, "x")
                for l in readlines(ser, 0.8):
                    if l.startswith("#"):
                        print(l)
                    elif l and l[0].isdigit():
                        f.write(l + "\n"); f.flush(); rows += 1   # keep the final a_off / d_off lines
            except serial.SerialException:
                pass
        finally:
            try:
                ser.close()
            except serial.SerialException:
                pass
    print(f"\nSaved {rows} stream lines to {out}")
    print(f"Saved {summaries} trial summaries to {out_trials}  ({ok} OK, {timeouts} timeouts)")


if __name__ == "__main__":
    main()
