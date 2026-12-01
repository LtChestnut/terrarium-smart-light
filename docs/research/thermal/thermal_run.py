"""Thermal test driver for the bring-up image. Runs phases (name, duty %, max seconds), writes one CSV per phase.
Opens COM3 without toggling DTR/RTS. Aborts (off) if NTC > 85 C. Always sends 'off' at the end."""
import serial, sys, time, csv, os
PORT, OUT = "COM3", sys.argv[1]
PHASES = [tuple(p.split(":")) for p in sys.argv[2:]]   # name:duty:max_s[:early]
LIMIT = 85.0

ser = serial.Serial()
ser.port, ser.baudrate, ser.timeout = PORT, 115200, 0.5
ser.dtr = False; ser.rts = False
ser.open()
def send(c):
    ser.write((c + "\n").encode()); ser.flush(); print(">>", c, flush=True)
def readline():
    return ser.readline().decode(errors="replace").strip()

try:
    time.sleep(0.5); ser.reset_input_buffer()
    send("off"); send("diag"); t_end = time.time() + 2
    while time.time() < t_end:
        l = readline()
        if l: print(l, flush=True)
    send("log 100000 5")
    for name, duty, max_s, *flags in PHASES:
        duty, max_s = float(duty), float(max_s)
        flags = ",".join(flags); early, rgb = "early" in flags, "rgb" in flags
        send("off" if duty == 0 else f"w {duty:g}")
        send("c 255 255 255" if rgb else "c 0 0 0")
        path = os.path.join(OUT, f"{name}.csv")
        rows, t0, host0 = [], None, time.time()
        with open(path, "w", newline="") as f:
            w = csv.writer(f); w.writerow(["t_s", "ntc_mv", "ntc_c", "duty_pct", "host_time"])
            while True:
                l = readline()
                if not l: continue
                if not l.startswith("LOG,"):
                    print(l, flush=True)
                    if "OVER-TEMPERATURE" in l: raise SystemExit("firmware trip")
                    continue
                _, t, mv, c, d = l.split(",")
                t, c = float(t), float(c)
                if t0 is None: t0 = t
                rel = t - t0
                w.writerow([f"{rel:.1f}", mv, f"{c:.2f}", d, time.strftime("%H:%M:%S")]); f.flush()
                rows.append((rel, c))
                if len(rows) == 1: print(f"{name} START {c:.2f} C rgb={rgb}", flush=True)
                if int(rel) % 60 == 0: print(f"{name} t={rel:.0f}s NTC={c:.2f}C duty={d}", flush=True)
                if c > LIMIT: send("off"); raise SystemExit(f"ABORT: NTC {c} > {LIMIT}")
                if rel >= max_s: break
                if early and rel > 900:
                    old = [r for r in rows if r[0] <= rel - 300]
                    if old and c - old[-1][1] < 0.3: print(f"{name}: levelled off at {rel:.0f}s", flush=True); break
        print(f"phase {name} done: {len(rows)} samples, last {rows[-1][1]:.2f} C", flush=True)
finally:
    send("off"); send("log 0 0"); time.sleep(0.5)
    while True:
        l = readline()
        if not l: break
        print(l, flush=True)
    ser.close(); print("COM3 closed", flush=True)
