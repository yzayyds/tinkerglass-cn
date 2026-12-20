// Prepare the small filesystem tree the device console's host-mode preview
// reads: the settings/menu indexes generated from an actual built bundle.
// It does not touch a G3. Usage: tsx device-preview-setup.ts <bundle.zip> <empty dir>
import { mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { readBundle } from "../../host/core/src/bundle.ts";
import { menuText, settingsText } from "../../host/core/src/plan.ts";

const [zip, rootArg] = process.argv.slice(2);
if (!zip || !rootArg) throw new Error("usage: device-preview-setup.ts <bundle.zip> <empty dir>");
const root = resolve(rootArg);
if (root.length < 8) throw new Error("refusing an overly short preview root");
rmSync(root, { recursive: true, force: true });
const bundle = await readBundle(new Uint8Array(readFileSync(zip)), "local");
const versionDir = join(root, "vendor", "tinkerglass", "current");
for (const dir of [versionDir, join(root, "data", "tinkerglass", "config"), join(root, "data", "tinkerglass", "run", "display"), join(root, "data", "tinkerglass", "log")]) {
  mkdirSync(dir, { recursive: true });
}
writeFileSync(join(versionDir, "settings"), settingsText(bundle.meta.mods));
writeFileSync(join(versionDir, "menu"), menuText(bundle.meta.mods));
console.log(root);
