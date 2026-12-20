import assert from "node:assert/strict";
import { test } from "node:test";
import { modSource } from "../../core/src/mod/source.ts";
import { isGitHubSource, safeModLink } from "../src/lib/mod-catalog.ts";

test("source badges accept safe links and recognize GitHub", () => {
  assert.equal(safeModLink("https://example.com/path"), "https://example.com/path");
  for (const link of ["javascript:alert(1)", "https://user:pass@example.com", "/relative"]) assert.equal(safeModLink(link), null);
  assert.equal(isGitHubSource(undefined, safeModLink("https://github.com/owner/example")), true);
  assert.equal(isGitHubSource(undefined, safeModLink("https://example.com/github.com")), false);
  assert.equal(isGitHubSource(modSource("https://github.enterprise.example/owner/example"), null), true);
  assert.equal(
    safeModLink("https://github.com/tinkerglass-org/eyepiece-pc/releases"),
    "https://tinkerglass-cn.pages.dev/downloads/eyepiece-pc/",
  );
});
