import assert from "node:assert/strict";
import { test } from "node:test";
import { zh } from "../src/lib/zh-cn/index.ts";

test("looks up exact UI copy and leaves unknown technical text alone", () => {
  assert.equal(zh("Mods"), "插件");
  assert.equal(zh("Open this page over https"), "请通过 HTTPS 打开本页面");
  assert.equal(zh("tinkerglass 0.5.0"), "tinkerglass 0.5.0");
  assert.equal(zh("AGPL-3.0-or-later"), "AGPL-3.0-or-later");
  // Already translated DOM must be left alone when the observer sees it again.
  assert.equal(zh("插件"), "插件");
});

test("keeps optional template captures false instead of turning them into text", () => {
  assert.equal(zh("v1.1.3 (latest)"), "v1.1.3（最新）");
  assert.equal(zh("v1.1.3 (latest, installed)"), "v1.1.3（最新，已安装）");
  assert.equal(zh("The goggles' own battery: 82 %, 27.5 °C (the pack's MCU report)"),
    "眼镜自身电量：82%，27.5 °C（电池包的 MCU 报告）");
  assert.equal(zh("The goggles' own battery: 82 %, charging, 27.5 °C (the pack's MCU report)"),
    "眼镜自身电量：82%，充电中，27.5 °C（电池包的 MCU 报告）");
});

test("translates dynamic messages with captured values", () => {
  assert.equal(zh("tinkerglass 0.5.0-dev-04ac06e is"), "tinkerglass 0.5.0-dev-04ac06e 是");
  assert.equal(zh("For DJI Goggles 3 · firmware 01.00.1600"), "适用于 DJI Goggles 3 · 固件 01.00.1600");
  assert.equal(zh("Theme: System (switch to Dark)"), "主题：跟随系统（切换到深色）");
  assert.equal(zh("about 1 min 20 s left"), "约 1 分 20 秒 后完成");
  assert.equal(zh("260 KB of 420 KB · 52 KB/s"), "260 KB / 420 KB · 52 KB/s");
  assert.equal(zh("Select a marketplace variant for https://github.com/a/b."),
    "请为 https://github.com/a/b 选择一个插件市场版本。");
  assert.equal(zh("Showing 3 of 8 mods"), "显示 3 / 8 个插件");
  assert.equal(zh("Update all (2)"), "全部更新（2）");
});

test("uses the reviewed plugin metadata, including names in detail titles", () => {
  assert.equal(zh("Aircraft List"), "飞机列表");
  assert.equal(zh("Aircraft List — tinkerglass"), "飞机列表 — tinkerglass");
  assert.equal(zh("Hide aircraft you don't fly from the goggles' Select Aircraft list."),
    "在眼镜的“选择飞行器”列表中隐藏你不飞的机型。");
  // Product names stay readable, and technical identifiers are not translated.
  assert.equal(zh("PC Display"), "PC Display");
  assert.equal(zh("zv902 1.0.1600"), "zv902 1.0.1600");
});

test("translates boot-start and error details without touching log text", () => {
  assert.equal(zh("It turned itself off: the boot hook is missing (DJI cleared the cache)."),
    "它已自动关闭：缺少开机启动钩子（DJI 清除了缓存）。");
  assert.equal(zh("It turned itself off: two starts in a row didn't run 35 s without trouble."),
    "它已自动关闭：连续 2 次启动均未能在 35 秒内正常运行。");
  assert.equal(zh("The mods started, but stopped before their final check (most likely pcdisplay). The previous version is back."),
    "插件已启动，但在最终检查前停止（最可能的原因：pcdisplay）。 已恢复上一个版本。");
});
