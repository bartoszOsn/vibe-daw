# Temporary (T-233): repeats one test in parallel processes under load; when one hangs, prints the stacks of all threads.
import glob, os, subprocess, sys, threading, time

exe, name, workers, burners, minutes, limit = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), float(sys.argv[5]), float(sys.argv[6])
target = int(sys.argv[7]) if len(sys.argv) > 7 else 10**9
end = time.time() + minutes * 60
lock = threading.Lock()
stats = {"pass": 0, "fail": 0, "hang": 0}
cdb = next(iter(glob.glob(r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe")), None)
print("cdb:", cdb, "gdb" if os.name != "nt" else "", flush=True)

def stacks(pid):
    if os.name == "nt":
        if not cdb:
            return "no cdb"
        cmd = [cdb, "-p", str(pid), "-pv", "-lines", "-y", os.path.dirname(exe), "-c", ".lines -e; ~*kn 60; !locks; q"]
    else:
        cmd = ["gdb", "-p", str(pid), "-batch", "-ex", "set pagination off", "-ex", "thread apply all bt 45"]
    try:
        return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300).stdout.decode("utf-8", "replace")
    except Exception as e:
        return repr(e)

def worker(k):
    while time.time() < end and sum(stats.values()) < target and stats["hang"] < 4:
        t = time.time()
        log = f"hunt-{os.getpid()}-{k}.log"
        with open(log, "wb") as f:
            p = subprocess.Popen([exe, name], stdout=f, stderr=subprocess.STDOUT)
            try:
                code = p.wait(limit)
                kind = "pass" if code == 0 else "fail"
                text = ""
            except subprocess.TimeoutExpired:
                kind = "hang"
                text = stacks(p.pid)
                time.sleep(2)
                text += "\n######## SECOND SAMPLE\n" + stacks(p.pid)
                p.kill(); p.wait(); code = None
        with lock:
            stats[kind] += 1
            if kind != "pass":
                print(f"==== {kind} code={code} after {time.time()-t:.1f}s\n{open(log, errors='replace').read()[-6000:]}\n{text}", flush=True)
            if sum(stats.values()) % 20 == 0:
                print(time.strftime("%H:%M:%S"), stats, f"last {time.time()-t:.1f}s", flush=True)

burn = [subprocess.Popen([sys.executable, "-c", "while True: pass"]) for _ in range(burners)]
ts = [threading.Thread(target=worker, args=(k,)) for k in range(workers)]
[t.start() for t in ts]; [t.join() for t in ts]
[b.kill() for b in burn]
print("TOTAL", stats, flush=True)
sys.exit(1 if stats["hang"] or stats["fail"] else 0)
