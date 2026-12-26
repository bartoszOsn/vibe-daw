# Temporary (T-233): runs one test beside the tests that ran beside it when it hung; prints the stacks of a process that hangs.
import glob, os, random, subprocess, sys, threading, time

exe, victims, neighbours, minutes, limit = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), float(sys.argv[4]), float(sys.argv[5])
VICTIM = [os.environ.get("VICTIM", "T-213 AC5 a stop ends*")]
OTHER = ["T-213 AC1 reads are answered*", "T-213 AC1 stop and pause*", "T-213 AC1 quitting*", "T-213 AC1 stop and reads pass*",
         "T-213 AC1 an analysis gets on beside programs*", "T-213 AC1 a fault*", "T-213 AC5 a recorded file*",
         "T-137 AC2 layers are sample-aligned*", "T-137 AC1 a layer sends*", "T-119 AC1 an audio loop renders*",
         "T-120 AC1 splitting a looped MIDI*", "T-213 AC2 edits during*", "T-213 AC5 a recording is over*", "T-207 AC*", "T-028 clip.setStart*"]
end = time.time() + minutes * 60
lock = threading.Lock()
stats = {}
hangs = 0
cdb = next(iter(glob.glob(r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe")), None)
print("cdb:", cdb, flush=True)

def stacks(pid):
    if os.name == "nt":
        cmd = [cdb, "-p", str(pid), "-pv", "-lines", "-y", os.path.dirname(exe), "-c", ".lines -e; ~*kn 60; !locks; q"]
    else:
        cmd = ["gdb", "-p", str(pid), "-batch", "-ex", "set pagination off", "-ex", "thread apply all bt 45"]
    try:
        return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300).stdout.decode("utf-8", "replace")
    except Exception as e:
        return repr(e)

def worker(k, names):
    global hangs
    while time.time() < end and hangs < 40:
        name = random.choice(names)
        t = time.time()
        log = f"hunt-{os.getpid()}-{k}.log"
        text = ""
        with open(log, "wb") as f:
            p = subprocess.Popen([exe, name], stdout=f, stderr=subprocess.STDOUT)
            try:
                kind = "pass" if p.wait(limit) == 0 else "fail"
            except subprocess.TimeoutExpired:
                kind = "hang"
                text = stacks(p.pid)
                time.sleep(2)
                text += "\n######## SECOND SAMPLE\n" + stacks(p.pid)
                p.kill(); p.wait()
        with lock:
            hangs += kind == "hang" and name in VICTIM
            s = stats.setdefault(name, {"pass": 0, "fail": 0, "hang": 0})
            s[kind] += 1
            if name in VICTIM and kind != "pass":
                print(f"==== {kind} {name} code={p.returncode} after {time.time()-t:.1f}s\n{open(log, errors='replace').read()[-6000:]}\n{text}", flush=True)
            if name in VICTIM and s["pass"] % 25 == 0:
                print(time.strftime("%H:%M:%S"), name, s, f"last {time.time()-t:.1f}s", flush=True)

ts = [threading.Thread(target=worker, args=(k, VICTIM if k < victims else OTHER)) for k in range(victims + neighbours)]
[t.start() for t in ts]; [t.join() for t in ts]
for n, s in stats.items():
    print("TOTAL", n, s, flush=True)
sys.exit(1 if any(s["fail"] or s["hang"] for n, s in stats.items() if n in VICTIM) else 0)
