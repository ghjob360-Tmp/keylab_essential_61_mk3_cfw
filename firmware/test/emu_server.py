#!/usr/bin/env python3
"""JSON-lines bridge: lets the browser test talk to the emulated patched firmware."""
import json, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu import load_payload
import test_klx as T

hdr, payload = load_payload(sys.argv[1])
rig = T.Rig(payload)
rig.e.uc.mem_write(0x40022020, (1 << 21).to_bytes(4, "little"))   # OPTR.DUAL_BANK

def result():
    m, d = rig.take()
    return {"msgs": [[c, list(b)] for c, b in m], "din": [list(x) for x in d]}

print(json.dumps({"ready": True}), flush=True)
for line in sys.stdin:
    q = json.loads(line)
    op = q["op"]
    if op == "host":
        rig.host_send(bytes(q["data"]))
        r = result()
    elif op == "mcu":
        rig.mcu_send(bytes(q["data"])); r = result()
    elif op == "kb":
        rig.kb_send(bytes(q["data"]), q.get("mask", 3)); r = result()
    elif op == "flash":
        r = {"cfg": list(rig.e.read(0x0803C000, 2048))}
    else:
        r = {"error": op}
    print(json.dumps(r), flush=True)
