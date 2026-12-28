// Runs ESP Web Tools 12.3.3's own build choice (Di/Ui, cut from its install dialog) and its own
// ESP32-P4 variant rule against the live manifests, for every chip revision.
import fs from "node:fs";
const dlg = fs.readFileSync(process.argv[2], "utf8"), ib = fs.readFileSync(process.argv[3], "utf8");
const code = dlg.slice(dlg.indexOf("function Di("), dlg.indexOf("const Mi="));
const { Ui } = new Function(code + "; return { Ui };")();
// the variant rule, as written in the loader (both detection paths)
if (!ib.includes('this.chipFamily===Y&&this.chipRevision>=300?this.chipVariant="rev300":this.chipFamily===Y&&(this.chipVariant="rev0")')
    || !ib.includes('this.chipVariant=this.chipRevision>=300?"rev300":"rev0"')) throw new Error("variant rule changed");
const variant = (rev) => rev >= 300 ? "rev300" : "rev0";
const want = { "jc1060p470": (r) => r < 300 ? "jc1060p470-install" : null,
  "waveshare-7b": (r) => r < 300 ? "waveshare-7b-v1-install" : "waveshare-7b-install",
  "crowpanel-10": (r) => r < 300 ? "crowpanel-10-install" : "crowpanel-10-v2-install" };
let bad = 0;
for (const [b, f] of Object.entries(want)) {
  const m = JSON.parse(fs.readFileSync(`${process.argv[4]}/manifest-${b}.json`));
  for (const rev of [0, 1, 100, 101, 103, 199, 300, 301, 302, 399]) {
    const got = Ui(m, "ESP32-P4", variant(rev), 32, "UART");
    const file = got ? got.parts.map(p => p.path).join(",") : null, exp = f(rev);
    const okk = exp === null ? file === null : !!file && file.endsWith(`-${exp}.bin`);
    if (!okk || rev === 302) console.log(`${okk ? "ok  " : "FAIL"} ${b} v${Math.floor(rev/100)}.${rev%100} -> ${file ?? "refused"}`);
    if (!okk) bad++;
  }
}
console.log(bad ? `${bad} FAILED` : "all revisions pick the expected file"); process.exit(bad ? 1 : 0);
