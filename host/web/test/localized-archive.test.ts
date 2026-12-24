import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { readLocalModRelease } from "../../core/src/mod/compose.ts";
import { hasLocalizedVersion, localizedArchive, localizedVersions } from "../src/lib/localized-versions.ts";
import { pluginGuide } from "../src/lib/plugin-guide.ts";

const archiveDir = fileURLToPath(new URL("../static/localized-archive/", import.meta.url));

test("all archived Chinese builds are intact and keep their plugin identity", async () => {
  let count = 0;
  for (const [id, versions] of Object.entries(localizedArchive.releases)) {
    for (const [version, byPlatform] of Object.entries(versions)) {
      for (const [platform, entry] of Object.entries(byPlatform)) {
        assert.match(id, /^[a-z0-9_]+$/);
        assert.match(entry.sha256, /^[0-9a-f]{64}$/);
        assert.ok(entry.manifest.platforms[platform], `${id}@${version}: built for its listed platform`);
        const archive = new Uint8Array(readFileSync(`${archiveDir}/${entry.file}`));
        assert.equal(archive.length, entry.size, `${id}@${version} ${platform}: size`);
        const local = await readLocalModRelease(archive);
        assert.equal(local.sha256, entry.sha256, `${id}@${version} ${platform}: sha256`);
        assert.equal(local.mod.meta.manifest.id, id, `${id}@${version} ${platform}: id`);
        assert.equal(local.mod.meta.manifest.version, version, `${id}@${version} ${platform}: version`);
        count++;
      }
    }
  }
  assert.ok(count >= 44, `kept ${count} platform-specific localized releases`);
});

test("version labels remember older Chinese builds and still mark never-localized versions", () => {
  for (const [id, versions] of Object.entries({
    aircraft_list: ["1.1.3", "1.1.4", "1.2.0"],
    analog: ["0.7.0", "0.8.1", "0.9.0"],
    background: ["4.6.1", "4.6.2", "4.7.0"],
    network: ["0.3.2", "0.4.0"],
    pcdisplay: ["0.6.0", "0.7.0"],
    screencast: ["0.4.1", "0.6.0"],
    snow: ["2.0.0", "2.0.1"],
    themes: ["0.2.0", "0.2.1", "0.3.0"],
  })) {
    for (const version of versions) {
      assert.equal(hasLocalizedVersion(id, version), true, `${id}@${version}: archived`);
      assert.equal(pluginGuide(id, version)?.chinese, "verified", `${id}@${version}: Chinese label`);
    }
    assert.equal(pluginGuide(id, "99.0.0")?.chinese, "pending", `${id}: unknown newer version stays pending`);
  }
  // This old build uses a removed USB video API and cannot run on the current core.
  assert.equal(hasLocalizedVersion("pcdisplay", "0.5.3"), false);
  assert.equal(pluginGuide("pcdisplay", "0.5.3")?.chinese, "pending");
  // Its official manifest is no longer accepted, but our reviewed archive can
  // still supply the old localized release to the version menu.
  assert.equal(localizedArchive.releases.screencast["0.4.1"].zv902.manifest.version, "0.4.1");
  assert.equal(pluginGuide("screencast", "0.4.1")?.chinese, "verified");
  // Old archives were built for G3. Do not label their N3 variant Chinese.
  assert.equal(hasLocalizedVersion("analog", "0.8.1", "zv300"), false);
  assert.equal(pluginGuide("analog", "0.8.1", "zv300")?.chinese, "pending");
  // Latest N3-capable recommended plugins have real zv300 Chinese builds.
  for (const [id, version] of [["aircraft_list", "1.2.0"], ["analog", "0.9.0"], ["background", "4.7.0"], ["themes", "0.3.0"]]) {
    assert.equal(hasLocalizedVersion(id, version, "zv902"), true, `${id}@${version}: G3 build`);
    assert.equal(hasLocalizedVersion(id, version, "zv300"), true, `${id}@${version}: N3 build`);
    assert.equal(pluginGuide(id, version, "zv300")?.chinese, "verified");
  }
  assert.equal(hasLocalizedVersion("zoladkow_dvraudio", "0.4.0", "zv300"), true);
  assert.equal(hasLocalizedVersion("zoladkow_dvraudio", "0.4.0", "zv902"), false);
  // Snow 2.x is alpha upstream; our Chinese guide deliberately recommends it
  // and its G3 localization must therefore be eligible for the curated alpha exception.
  assert.equal(pluginGuide("snow", "2.0.1", "zv902")?.chinese, "verified");
  assert.equal(pluginGuide("snow", "2.0.1", "zv902")?.fit, "recommended");
  assert.deepEqual(localizedVersions("analog").sort(), ["0.7.0", "0.8.1", "0.9.0"]);
});
