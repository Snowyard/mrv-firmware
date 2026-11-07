#!/usr/bin/env python3
"""
mrv_log.py - save the Opta's 'T' printout (time + CH1 voltage) to a CSV file.

Needs firmware opta-0.3.7 or later, and pyserial:   pip3 install pyserial

Usage (close the Arduino Serial Monitor first, only one program can use the port):
    python3 mrv_log.py                      # finds the Opta, writes mrv_log_YYYY-MM-DD_HHMMSS.csv
    python3 mrv_log.py run1.csv             # choose the file name
    python3 mrv_log.py run1.csv /dev/cu.usbmodem1101   # choose the port too

Press Ctrl+C to stop. The CSV has one row per reading (a blank voltage = the meter didn't answer):
    time_s, voltage_V
    0.000,  118.37
    0.307,
"""
import csv
import datetime
import glob
import re
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial is not installed. Run:  pip3 install pyserial")

BAUD = 115200
LINE = re.compile(r"^\s*(-?\d+\.\d+)\s*s\s+(?:(-?\d+\.\d+)\s*V|(MISS))\s*$")


def find_port():
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*") + glob.glob("COM[0-9]*"))
    if not ports:
        sys.exit("No Opta found. Plug it in, or give the port, e.g.  python3 mrv_log.py run1.csv /dev/cu.usbmodem1101")
    if len(ports) > 1:
        print("Several ports found, using", ports[0], "(give the port as the 2nd argument to choose)")
    return ports[0]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else datetime.datetime.now().strftime("mrv_log_%Y-%m-%d_%H%M%S.csv")
    port = sys.argv[2] if len(sys.argv) > 2 else find_port()

    try:
        ser = serial.Serial(port, BAUD, timeout=0.5)
    except serial.SerialException as e:
        sys.exit(f"Could not open {port}: {e}\nIs the Arduino Serial Monitor still open? Close it and try again.")
    time.sleep(1.0)
    ser.reset_input_buffer()

    # 'T' is a toggle. The printout may already be running (e.g. left on from the Serial Monitor),
    # so wait for the Opta's own "[time] ON" / "[time] OFF" reply rather than trusting reading lines.
    ser.write(b"T\n")
    on = False
    t_end = time.time() + 4
    while time.time() < t_end and not on:
        msg = ser.readline().decode(errors="replace").strip()
        if "[time] OFF" in msg:                # it was already on and we just turned it off: turn it back on
            ser.write(b"T\n")
        elif "[time] ON" in msg:
            on = True
    if not on:
        sys.exit("The Opta didn't answer 'T'. Check it is running opta-0.3.7 or later (first line of the Serial Monitor).")

    rows = 0
    print(f"Logging {port} to {out}   (Ctrl+C to stop)")
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["time_s", "voltage_V"])
        try:
            while True:
                msg = ser.readline().decode(errors="replace").strip()
                m = LINE.match(msg)
                if not m:
                    continue                       # header and other messages are skipped
                t, v, miss = m.groups()
                w.writerow([t, "" if miss else v])
                f.flush()                          # nothing is lost if the cable is pulled
                rows += 1
                print(f"{t:>9} s  {('MISS' if miss else v + ' V'):>10}")
        except KeyboardInterrupt:
            pass
        finally:
            try:
                ser.write(b"T\n")                  # turn the printout off again
                ser.close()
            except serial.SerialException:
                pass
    print(f"\nSaved {rows} readings to {out}")


if __name__ == "__main__":
    main()
