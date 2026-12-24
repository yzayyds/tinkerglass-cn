// Editorial guidance for the Chinese community build. These labels describe
// the translation state and ordinary-user usefulness; they are not upstream
// maturity or trust ratings.
import { hasLocalizedVersion } from "./localized-versions.ts";

export type ChineseState = "verified" | "pending";
export type UserFit = "recommended" | "optional" | "avoid";
export type PluginGuide = { chinese: ChineseState; fit: UserFit; outdated?: boolean };
/** Latest version included in the bundled Chinese build. */
const testedVersions: Record<string, string> = {
  aircraft_list: "1.2.0", analog: "0.9.0", background: "4.7.0", backpack: "0.2.0",
  bfconfig: "0.2.1", crashtest: "1.0.2", dgalants_clock: "0.1.1",
  fwdump: "1.1.0", lookup: "1.0.0", maxde_doom: "0.9.2", network: "0.4.0",
  osd_fonts: "0.4.1", overlap: "0.4.1", pcdisplay: "0.7.0", qol: "0.1.0",
  raw_stream: "0.1.5", realview_wide: "0.6.2", riebart_stereodoom: "0.1.0",
  screencast: "0.6.0", snow: "2.0.1", sounds: "1.3.1", template: "1.0.2", themes: "0.3.0",
  open_ofdm: "0.2.1", twotoz_analog: "0.1.92", zoladkow_dvraudio: "0.4.0",
};

const guide: Record<string, PluginGuide> = {
  aircraft_list: { chinese: "verified", fit: "recommended" },
  analog: { chinese: "verified", fit: "recommended" },
  background: { chinese: "verified", fit: "recommended" },
  bfconfig: { chinese: "verified", fit: "optional" },
  dgalants_clock: { chinese: "verified", fit: "optional" },
  crashtest: { chinese: "verified", fit: "avoid" },
  maxde_doom: { chinese: "verified", fit: "optional" },
  backpack: { chinese: "verified", fit: "optional" },
  fwdump: { chinese: "verified", fit: "avoid" },
  lookup: { chinese: "verified", fit: "optional" },
  network: { chinese: "verified", fit: "optional" },
  osd_fonts: { chinese: "verified", fit: "recommended" },
  overlap: { chinese: "verified", fit: "optional" },
  pcdisplay: { chinese: "verified", fit: "recommended" },
  qol: { chinese: "verified", fit: "optional" },
  raw_stream: { chinese: "verified", fit: "optional" },
  realview_wide: { chinese: "verified", fit: "optional" },
  screencast: { chinese: "verified", fit: "recommended" },
  snow: { chinese: "verified", fit: "recommended" },
  sounds: { chinese: "verified", fit: "recommended" },
  riebart_stereodoom: { chinese: "verified", fit: "optional" },
  template: { chinese: "verified", fit: "avoid" },
  themes: { chinese: "verified", fit: "recommended" },
  open_ofdm: { chinese: "verified", fit: "optional" },
  twotoz_analog: { chinese: "verified", fit: "optional" },
  zoladkow_dvraudio: { chinese: "verified", fit: "optional" },
};

export const chineseLabels: Record<ChineseState, string> = {
  verified: "已完成汉化",
  pending: "还没完成汉化",
};
export const fitLabels: Record<UserFit, string> = {
  recommended: "推荐安装",
  optional: "非必要 · 按需",
  avoid: "普通用户不建议",
};
export const fitNotes: Record<UserFit, string> = {
  recommended: "对大多数人有实际帮助，优先看这些。",
  optional: "只在特定玩法、设备或进阶需求下有用，普通用户可以先不装。",
  avoid: "测试、开发或底层维护用途；普通用户不需要安装。",
};

export function pluginGuide(id: string, version?: string, platform?: string): PluginGuide | undefined {
  const known = guide[id];
  // New plugins appear in the official catalog without a Chinese review.
  // Surface them immediately as untranslated and on-demand until reviewed.
  if (!known) return { chinese: "pending", fit: "optional" };
  if (known.chinese === "verified" && version && testedVersions[id] &&
      !hasLocalizedVersion(id, version, platform)) {
    // The official catalog is fetched live. A newer release keeps its
    // usefulness label, but its translation is not yet verified for this UI.
    return { ...known, chinese: "pending", outdated: true };
  }
  return known;
}

const chineseNames: Record<string, string> = {
  aircraft_list: "飞机列表", analog: "模拟 FPV", background: "背景", bfconfig: "BF 调参器",
  dgalants_clock: "时钟", crashtest: "崩溃测试",
  maxde_doom: "Doom", backpack: "ELRS 背包", fwdump: "固件转储", lookup: "抬头提醒",
  network: "网络", osd_fonts: "OSD 字体", overlap: "OverLap", pcdisplay: "PC Display",
  qol: "体验优化", raw_stream: "RAW 码流", realview_wide: "宽屏 Real View",
  screencast: "屏幕投送", snow: "雪景", sounds: "音效", riebart_stereodoom: "StereoDoom",
  template: "模板", themes: "主题",
  open_ofdm: "OpenOFDM", twotoz_analog: "Raven 模拟图传", zoladkow_dvraudio: "DVR 音频",
};

export function pluginChineseName(id: string): string {
  return chineseNames[id] ?? id;
}

export function guideIds(chinese?: ChineseState, fit?: UserFit): string[] {
  return Object.entries(guide)
    .filter(([, value]) => (!chinese || value.chinese === chinese) && (!fit || value.fit === fit))
    .map(([id]) => id);
}
