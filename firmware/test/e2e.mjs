// End-to-end: real Chromium + the web app + WebMIDI mock wired to the emulated patched firmware.
//   node test/e2e.mjs <official.kle3> <patched-by-python.kle3> <screenshot-dir>
import { createRequire } from "node:module";
const { chromium } = createRequire(import.meta.url)("playwright");
import { spawn, execFileSync } from "node:child_process";
import { createInterface } from "node:readline";
import path from "node:path";
import fs from "node:fs";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const [official, pyPatched, shotDir] = process.argv.slice(2);
const appUrl = "file://" + path.resolve(here, "../../webapp/index.html");

// ---------------------------------------------------------------- emulator
const emu = spawn("python3", ["-I", path.join(here, "emu_server.py"), pyPatched], { stdio: ["pipe", "pipe", "inherit"] });
const rl = createInterface({ input: emu.stdout });
const pending = [];
rl.on("line", (l) => { const p = pending.shift(); p && p(JSON.parse(l)); });
const emuCall = (q) => new Promise((res) => { pending.push(res); emu.stdin.write(JSON.stringify(q) + "\n"); });
await new Promise((res) => pending.push(res));      // first line is {"ready":true}

let pass = 0, fail = 0;
const check = (name, cond, info = "") => { if (cond) { pass++; console.log("  ok  ", name); } else { fail++; console.log("  FAIL", name, info); } };

const browser = await chromium.launch();
const ctx = await browser.newContext({ acceptDownloads: true, viewport: { width: 1200, height: 900 } });
const page = await ctx.newPage();
page.on("pageerror", (e) => { fail++; console.log("  PAGE ERROR", e.message); });

// cable -> input port name
await page.exposeFunction("__emuHost", async (bytes) => emuCall({ op: "host", data: bytes }));
await page.addInitScript(() => {
  const mk = (id, name) => ({ id, name, manufacturer: "Arturia", state: "connected", type: "input", onmidimessage: null });
  const ins = { 0: mk("i0", "KL Essential 61 mk3 MIDI"), 2: mk("i2", "KL Essential 61 mk3 MCU/HUI"), 3: mk("i3", "KL Essential 61 mk3 ALV") };
  window.__din = [];
  window.__deliver = (r) => {
    for (const [cable, data] of r.msgs) {
      const p = ins[cable]; if (p && p.onmidimessage) p.onmidimessage({ data: new Uint8Array(data) });
    }
    window.__din.push(...r.din);
  };
  const out = { id: "o0", name: "KL Essential 61 mk3 MIDI", type: "output", state: "connected",
    send(bytes) { window.__emuHost(Array.from(bytes)).then(window.__deliver); } };
  navigator.requestMIDIAccess = async () => ({
    inputs: new Map(Object.values(ins).map((p) => [p.id, p])),
    outputs: new Map([[out.id, out]]), onstatechange: null, sysexEnabled: true });
});
const press = async (op, data, mask) => { const r = await emuCall({ op, data, mask }); await page.evaluate((r) => window.__deliver(r), r); return r; };
const toast = () => page.locator("#toast").textContent();

await page.goto(appUrl);
console.log("[web] connect");
await page.click("#btnConnect");
await page.waitForFunction(() => document.querySelector("#connText").textContent.startsWith("KLX"));
check("status shows KLX version", (await page.textContent("#connText")) === "KLX 1.0.0", await page.textContent("#connText"));

console.log("[web] SEQTRAK MMC preset -> apply");
await page.selectOption("#presetSel", "seqtrak_mmc");
check("12 preset rules added", (await page.locator(".rule").count()) === 12);
await page.click("#btnApply");
await page.waitForFunction(() => document.querySelector("#toast").textContent.includes("已套用"), null, { timeout: 60000 });
check("apply ok", (await toast()).includes("已套用"), await toast());
let r = await press("mcu", [0x90, 0x5E, 0x7F]);
check("Play button -> MMC Play on USB", JSON.stringify(r.msgs) === JSON.stringify([[0, [0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7]]]), JSON.stringify(r));
check("Play button -> MMC Play on DIN", JSON.stringify(r.din) === JSON.stringify([[0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7]]), JSON.stringify(r.din));
r = await press("mcu", [0x90, 0x5E, 0x00]);
check("Play release blocked", r.msgs.length === 0 && r.din.length === 0, JSON.stringify(r));
r = await press("mcu", [0x90, 0x56, 0x7F]);
check("Loop -> MMC Pause", JSON.stringify(r.msgs) === JSON.stringify([[0, [0xF0, 0x7F, 0x7F, 0x06, 0x09, 0xF7]]]), JSON.stringify(r));
await page.click('#nav button[data-p="monitor"]');
const logText = await page.textContent("#log");
check("monitor shows MMC from keyboard", logText.includes("F0 7F 7F 06 09 F7"), logText);
if (shotDir) await page.screenshot({ path: path.join(shotDir, "monitor.png") });

console.log("[web] learn a fader");
await page.click('#nav button[data-p="rules"]');
await page.click("#btnAdd");
const last = page.locator(".rule").last();
await last.locator('[data-a="learn"]').click();
await press("kb", [0xB2, 0x49, 0x40], 3);
const learned = await page.evaluate(() => JSON.parse(localStorage.getItem("klx.rules")).at(-1));
check("learn filled src/type/ch/d1", learned.src === "USB" && learned.type === "cc" && learned.ch === 3 && learned.d1 === 0x49, JSON.stringify(learned));
await last.locator('input[data-k="out"]').fill("F0 43 10 4C ch v F7");
await last.locator('input[data-k="out"]').press("Tab");
await page.locator(".rule").last().locator('select[data-k="d2mode"]').selectOption("any");
await page.locator(".rule").last().locator('input[data-k="pass"]').check();

console.log("[web] save to flash");
await page.click("#btnSave");
await page.waitForFunction(() => document.querySelector("#toast").textContent.includes("已儲存"), null, { timeout: 90000 });
check("save ok", (await toast()).includes("已儲存"), await toast());
const cfgWeb = await page.evaluate(() => Array.from(buildConfig()));
const fl = await emuCall({ op: "flash" });
check("flash content == config built by web app", JSON.stringify(fl.cfg) === JSON.stringify(cfgWeb));
r = await press("kb", [0xB2, 0x49, 0x21], 3);
check("learned fader -> sysex with ch/value + original", JSON.stringify(r.msgs) === JSON.stringify([[0, [0xF0, 0x43, 0x10, 0x4C, 0x02, 0x21, 0xF7]], [0, [0xB2, 0x49, 0x21]]]), JSON.stringify(r.msgs));

console.log("[web] read back from device");
await page.evaluate(() => { rules = []; renderRules(); });
await page.click("#btnRead");
await page.waitForFunction(() => document.querySelector("#toast").textContent.includes("讀到"), null, { timeout: 60000 });
check("read 13 rules back", (await page.locator(".rule").count()) === 13, await toast());
const back = await page.evaluate(() => Array.from(buildConfig()));
check("read-back config identical", JSON.stringify(back) === JSON.stringify(cfgWeb));
if (shotDir) await page.screenshot({ path: path.join(shotDir, "rules.png"), fullPage: false });

console.log("[web] device page / test send / bypass");
await page.click('#nav button[data-p="device"]');
await page.click("#btnHello");
await page.waitForTimeout(300);
const dev = await page.textContent("#devInfo");
check("device info shows 13 rules + flash saved", dev.includes("13 條") && dev.includes("有"), dev);
await page.evaluate(() => { window.__din = []; });
await page.click("#btnTest");
await page.waitForFunction(() => document.querySelector("#toast").textContent.includes("已送出"));
check("test send reached DIN", JSON.stringify(await page.evaluate(() => window.__din)) === JSON.stringify([[0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7]]));
await page.click("#btnBypass");
await page.waitForFunction(() => document.querySelector("#btnBypass").textContent.includes("恢復"));
r = await press("mcu", [0x90, 0x5E, 0x7F]);
check("bypass -> original MCU note passes", JSON.stringify(r.msgs) === JSON.stringify([[2, [0x90, 0x5E, 0x7F]]]), JSON.stringify(r));
await page.click("#btnBypass");
if (shotDir) await page.screenshot({ path: path.join(shotDir, "device.png") });

console.log("[web] firmware builder");
await page.click('#nav button[data-p="firmware"]');
await page.setInputFiles("#fwFile", official);
const [dl] = await Promise.all([page.waitForEvent("download"), page.click("#btnBuild")]);
const webOut = path.join(shotDir || "/tmp", "web_built.kle3");
await dl.saveAs(webOut);
check("download name", dl.suggestedFilename().endsWith("_klx.kle3"), dl.suggestedFilename());
const cmp = execFileSync("python3", ["-I", "-c", `
import zipfile,sys
a=zipfile.ZipFile(sys.argv[1]); b=zipfile.ZipFile(sys.argv[2])
na=sorted(a.namelist()); nb=sorted(b.namelist())
print('same' if na==nb and all(a.read(n)==b.read(n) for n in na) else 'diff')`, webOut, pyPatched]).toString().trim();
check("browser-built firmware == python-built firmware (byte for byte)", cmp === "same", cmp);
if (shotDir) await page.screenshot({ path: path.join(shotDir, "firmware.png") });

await browser.close();
emu.stdin.end();
console.log(`\n${pass} passed, ${fail} failed`);
process.exit(fail ? 1 : 0);
