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

test("translates the complete first-run risk confirmation dialog", () => {
  const expected = {
    "Before you continue": "继续之前，请先了解风险",
    "tinkerglass is free, open-source software that modifies your goggles.": "tinkerglass 是免费的开源软件，会修改你的眼镜。",
    "No guarantees": "不提供任何保证",
    "tinkerglass is free software, provided as is, without warranty of any kind (AGPL-3.0). It is tested on the supported firmware, but not on every pair of goggles.":
      "tinkerglass 是自由软件，按“现状”提供，不附带任何形式的担保（AGPL-3.0）。它已在受支持的固件上测试，但并未在每一副眼镜上逐一测试。",
    "May affect DJI's warranty": "可能影响 DJI 保修",
    "DJI may refuse warranty or repair for goggles that were modified. Uninstalling removes tinkerglass from the goggles.":
      "对于被改装过的眼镜，DJI 可能拒绝保修或维修。卸载会从眼镜中移除 tinkerglass。",
    "Can brick goggles": "可能导致眼镜变砖",
    "Unlikely: tinkerglass keeps to its own files, falls back to the stock menu when something fails, and tapping BACK repeatedly from power-on (until about 25 s in) starts the goggles stock. Still, we cannot rule out a failure that stops them from starting.":
      "概率很低：tinkerglass 只改动自己的文件，出现问题时回退到原厂菜单，而且从开机起反复按 BACK（约 25 秒内）可让眼镜启动到原厂系统。不过，仍无法完全排除导致眼镜无法启动的故障。",
    "Uninstall other mods": "先卸载其他插件",
    "Other mods and modification tools can conflict with tinkerglass. Remove them with their own uninstallers first, so the goggles start from their stock state.":
      "其他插件和修改工具可能与 tinkerglass 冲突。请先用它们各自的卸载工具移除，让眼镜从原厂状态启动。",
    "Test on the ground": "先在地面测试",
    "Try tinkerglass and every new mod on the bench before you fly with them. A problem on the ground is harmless; in the air it is not.":
      "在地面测试 tinkerglass 和每个新插件，确认正常后再起飞。地面上出问题没有危险，空中出问题就很危险。",
    "Continuing enables developer access and a temporary helper until the goggles restart. Nothing is installed yet.":
      "继续后会开启开发者访问权限和一个临时助手，直到眼镜重启。目前尚未安装任何内容。",
    "I understand, continue": "我已了解，继续",
    "Cancel": "取消",
  };
  for (const [source, translated] of Object.entries(expected)) assert.equal(zh(source), translated, source);
});
