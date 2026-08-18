#!/usr/bin/env python3
# tests/dist_coordinator.py — S3 coordinator for the distributed test.
# Listens, serves 6 disjoint jobs of sum(i*i) across 2 TECH nodes,
# merges results id-ordered, verifies against the closed form, HALTs nodes.
import socket, subprocess, sys, time, os

PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 17931
NPROC = int(sys.argv[1]) if len(sys.argv) > 1 else 2
N = 96
CHUNKS = 6
EXPECT_TOTAL = sum(i * i for i in range(N))

srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", PORT))
srv.listen(4)

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
vm = os.path.join(root, "bootstrap/stage0/vm")
tbc = os.path.join(root, "build/dist_node.tbc")

procs = [subprocess.Popen([vm, tbc, str(PORT)],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True)
         for _ in range(NPROC)]

conns = []
try:
    srv.settimeout(15)
    for _ in range(NPROC):
        c, _ = srv.accept()
        c.settimeout(15)
        conns.append(c)

    jobs = []
    lo = 0
    for k in range(CHUNKS):
        cnt = N // CHUNKS
        jobs.append((k, lo, cnt))
        lo += cnt

    # round-robin dispatch
    results = {}
    for idx, (jid, start, cnt) in enumerate(jobs):
        conns[idx % NPROC].sendall(f"JOB {jid} {start} {cnt}\n".encode())

    bufs = [b""] * NPROC
    done = 0
    t0 = time.time()
    while done < CHUNKS and time.time() - t0 < 20:
        for ci, c in enumerate(conns):
            try:
                data = c.recv(1024)
            except socket.timeout:
                continue
            if not data:
                continue
            bufs[ci] += data
            while b"\n" in bufs[ci]:
                line, bufs[ci] = bufs[ci].split(b"\n", 1)
                parts = line.decode().split()
                if len(parts) == 3 and parts[0] == "DONE":
                    results[int(parts[1])] = int(parts[2])
                    done += 1
    for c in conns:
        try:
            c.sendall(b"HALT\n")
        except OSError:
            pass

    ok = len(results) == CHUNKS
    per_chunk = {}
    for jid, start, cnt in jobs:
        per_chunk[jid] = sum(i * i for i in range(start, start + cnt))
    for jid in range(CHUNKS):
        if results.get(jid) != per_chunk[jid]:
            ok = False
            print(f"chunk {jid}: {results.get(jid)} != {per_chunk[jid]}")
    total = sum(results.get(j, 0) for j in range(CHUNKS))
    print(f"merged-total: {total}")
    print(f"closed-form:  {EXPECT_TOTAL}")
    if total != EXPECT_TOTAL:
        ok = False
    for p in procs:
        out, _ = p.communicate(timeout=15)
        sys.stdout.write(out)
    print(f"distributed-{NPROC}node: PASS" if ok else "distributed: FAIL")
    sys.exit(0 if ok else 1)
finally:
    for c in conns:
        c.close()
    srv.close()
    for p in procs:
        if p.poll() is None:
            p.kill()
