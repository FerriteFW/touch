// Page test for the install log: the real page from the local server, live manifests, and a stand-in for
// <esp-web-install-button> that opens the dialog the way the real one does (manifestPath from the attribute).
import { chromium } from "playwright-core";
import fs from "node:fs";
const LIVE = process.argv[2], URL0 = "http://127.0.0.1:8765/index.html";
const STUB = `customElements.define("esp-web-install-button", class extends HTMLElement {
  connectedCallback() { this.querySelector('[slot="activate"]').addEventListener("click", () => {
    const d = document.createElement("ewt-install-dialog");
    d.manifestPath = this.manifest || this.getAttribute("manifest"); document.body.appendChild(d); }); } });`;
const b = await chromium.launch({ executablePath: "/usr/bin/chromium" });
const ctx = await b.newContext({ acceptDownloads: true });
await ctx.route(/unpkg\.com\/tasmota-esp-web-tools/, r => r.fulfill({ contentType: "text/javascript", body: STUB }));
await ctx.route(/\/firmware\/manifest-[a-z0-9-]+\.json/, r => r.fulfill({ contentType: "application/json",
  body: fs.readFileSync(`${LIVE}/${r.request().url().split("/").pop()}`) }));
const p = await ctx.newPage(); let fails = 0;
const check = (c, t) => { console.log(`${c ? "ok  " : "FAIL"} ${t}`); if (!c) fails++; };
p.on("pageerror", e => check(false, `page error: ${e.message}`));
await p.goto(URL0); await p.evaluate(() => localStorage.clear()); await p.reload();

// 1. the choice survives a reload
await p.click('input[value="waveshare-7b"]'); await p.reload(); await p.waitForTimeout(300);
check(await p.isChecked('input[value="waveshare-7b"]'), "Waveshare still selected after reload");
check((await p.getAttribute("#btn", "manifest")) === "firmware/manifest-waveshare-7b.json", "button points at the Waveshare manifest");

// 2. an install on a v3.2 chip, states as the real installer sets them
async function install(states) {
  await p.check("#ok"); await p.click("#go");
  await p.waitForSelector("ewt-install-dialog", { state: "attached" });
  await p.evaluate(() => { window.esploader = { chipRevision: 302 }; });
  for (const s of states) { await p.evaluate(s => { document.querySelector("ewt-install-dialog")._installState = s; }, s); await p.waitForTimeout(250); }
  await p.evaluate(() => document.querySelector("ewt-install-dialog").remove()); await p.waitForTimeout(300);
}
const m = JSON.parse(fs.readFileSync(`${LIVE}/manifest-waveshare-7b.json`)), build = m.builds.find(x => x.chipVariant === "rev300");
const base = { manifest: m, chipFamily: "ESP32-P4", chipVariant: "rev300", flashSize: "32MB" };
await install([
  { ...base, state: "initializing", message: "Initialized. Found ESP32-P4 (rev300), 32MB", details: { done: true } },
  { ...base, state: "manifest", message: "Manifest fetched", details: { done: true }, build },
  { ...base, state: "preparing", message: "Installation prepared", details: { done: true }, build },
  ...[0, 3, 10, 26, 30, 51, 77, 99, 100].map(pct => ({ ...base, build, state: "writing", message: `Writing progress: ${pct}%`, details: { bytesTotal: 1, bytesWritten: 1, percentage: pct } })),
  { ...base, build, state: "finished", message: "All done!", details: { done: true } } ]);
let log = await p.evaluate(() => window.ftInstallLog());
const has = (re) => log.some(l => re.test(l));
check(has(/Install pressed: Waveshare ESP32-P4-WIFI6-Touch-LCD-7B \(waveshare-7b\), manifest firmware\/manifest-waveshare-7b\.json, LIMITED BETA · 0\.1\.0-beta\.5/), "logs the panel picked and the manifest at Install");
check(has(/installer opened with manifest firmware\/manifest-waveshare-7b\.json/), "logs the manifest the installer opened");
check(has(/chip ESP32-P4 rev300 revision 302 \| flash 32MB \| build rev300: ferrite-touch-0\.1\.0-beta\.5-waveshare-7b-install\.bin/), "logs chip, revision, flash and the file chosen");
check(log.filter(l => /writing:/.test(l)).length === 5, `writing progress in 25% steps (${log.filter(l => /writing:/.test(l)).length} lines)`);
check(has(/finished: All done!/) && has(/installer closed/), "logs the finish and the close");

// 3. Guition picked on a v3 chip: the refusal is logged
await p.click('input[value="jc1060p470"]'); await p.waitForTimeout(300);
await install([{ manifest: {}, chipFamily: "ESP32-P4", chipVariant: "rev300", state: "error",
  message: "Your ESP32-P4 (rev300) is not supported by this firmware.", details: { error: "not_supported", details: "ESP32-P4" } }]);
log = await p.evaluate(() => window.ftInstallLog());
check(has(/Install pressed: Guition JC1060P470 V2/) && has(/error: Your ESP32-P4 \(rev300\) is not supported.*error not_supported: ESP32-P4/), "logs a refused install and why");

// 4. the log survives a reload and goes into the downloaded report
await p.reload(); await p.waitForTimeout(300);
check(await p.isEnabled("#dSave"), "Download the report is on with only an install log");
const [dl] = await Promise.all([p.waitForEvent("download"), p.click("#dSave")]);
const txt = fs.readFileSync(await dl.path(), "utf8");
check(txt.includes("---- install log (this browser) ----") && txt.includes("waveshare-7b-install.bin") && txt.includes("not_supported"), "report carries the install log after a reload");
fs.writeFileSync("report-sample.txt", txt);
await b.close(); console.log(fails ? `${fails} FAILED` : "all page checks pass"); process.exit(fails ? 1 : 0);
