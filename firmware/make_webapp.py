#!/usr/bin/env python3
"""Embed the built KLX blob + symbols into the web app (webapp/index.html)."""
import base64, json, os, re
HERE = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(HERE, "..", "webapp", "index.src.html"), encoding="utf-8").read()
blob = open(os.path.join(HERE, "build", "klx.bin"), "rb").read()
syms = {}
for line in open(os.path.join(HERE, "build", "klx.sym")):
    a, t, n = line.split()
    if n.startswith("klx_") and t == "T":
        syms[n] = int(a, 16)
need = ["klx_init", "klx_push_usb", "klx_push_mcu", "klx_push_din", "klx_stream_read", "klx_stream_isempty", "klx_usb_rx"]
assert all(n in syms for n in need), syms
sha = re.search(r'STOCK_PAYLOAD_SHA256 = "([0-9a-f]{64})"', open(os.path.join(HERE, "patch_kle3.py")).read()).group(1)
out = (src.replace('"/*KLX_BLOB*/"', json.dumps(base64.b64encode(blob).decode()))
          .replace("/*KLX_SYMS*/{}", json.dumps({n: syms[n] for n in need}))
          .replace('"/*STOCK_SHA256*/"', json.dumps(sha)))
assert "/*KLX" not in out and "/*STOCK" not in out
open(os.path.join(HERE, "..", "webapp", "index.html"), "w", encoding="utf-8").write(out)
print("webapp/index.html written,", len(out), "bytes")
