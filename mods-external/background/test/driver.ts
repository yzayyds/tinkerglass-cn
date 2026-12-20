// The background mod's choice logic (choice.h), built for this machine (driver.c) for the tests.
import { execFileSync } from "node:child_process";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const MOD = resolve(dirname(fileURLToPath(import.meta.url)), "..");

/** Compile the driver into `dir`; returns a function that runs commands (tab-separated
 *  fields) and returns the answer lines of each. */
export function buildDriver(dir: string): (...cmds: string[][]) => string[][] {
  const bin = join(dir, "background-driver");
  execFileSync("cc", ["-O2", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
    "-o", bin, join(MOD, "test/driver.c")], { stdio: "inherit" });
  return (...cmds) => {
    const out = execFileSync(bin, { input: cmds.map((c) => c.join("\t")).join("\n") + "\n" }).toString();
    return out.split("--\n").slice(0, -1).map((b) => b.split("\n").filter(Boolean));
  };
}
