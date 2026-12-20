// Editorial guidance for the Chinese community build. These labels describe
// the translation state and ordinary-user usefulness; they are not upstream
// maturity or trust ratings.
export type ChineseState = "verified" | "pending";
export type UserFit = "recommended" | "optional" | "avoid";
export type PluginGuide = { chinese: ChineseState; fit: UserFit; outdated?: boolean };
/** Visible version that was actually installed and passed the G3 health check. */
const testedVersions: Record<string, string> = {
  aircraft_list: "1.1.3", analog: "0.7.0", background: "4.6.1", dgalants_clock: "0.1.1",
  maxde_doom: "0.9.2", network: "0.3.2", osd_fonts: "0.4.1", pcdisplay: "0.5.3",
  qol: "0.1.0", riebart_stereodoom: "0.1.0", screencast: "0.4.1", sounds: "1.3.1", themes: "0.2.0",
};

const guide: Record<string, PluginGuide> = {
  aircraft_list: { chinese: "verified", fit: "recommended" },
  analog: { chinese: "verified", fit: "optional" },
  background: { chinese: "verified", fit: "recommended" },
  bfconfig: { chinese: "pending", fit: "optional" },
  clock: { chinese: "pending", fit: "optional" },
  dgalants_clock: { chinese: "verified", fit: "optional" },
  crashtest: { chinese: "pending", fit: "avoid" },
  maxde_doom: { chinese: "verified", fit: "optional" },
  backpack: { chinese: "pending", fit: "optional" },
  fwdump: { chinese: "pending", fit: "avoid" },
  lookup: { chinese: "pending", fit: "optional" },
  network: { chinese: "verified", fit: "recommended" },
  osd_fonts: { chinese: "verified", fit: "recommended" },
  overlap: { chinese: "pending", fit: "optional" },
  pcdisplay: { chinese: "verified", fit: "recommended" },
  qol: { chinese: "verified", fit: "recommended" },
  raw_stream_unlocker: { chinese: "pending", fit: "optional" },
  realview_wide: { chinese: "pending", fit: "optional" },
  screencast: { chinese: "verified", fit: "recommended" },
  snow: { chinese: "pending", fit: "optional" },
  sounds: { chinese: "verified", fit: "recommended" },
  riebart_stereodoom: { chinese: "verified", fit: "optional" },
  template: { chinese: "pending", fit: "avoid" },
  themes: { chinese: "verified", fit: "optional" },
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

export function pluginGuide(id: string, version?: string): PluginGuide | undefined {
  const known = guide[id];
  if (!known) return undefined;
  if (known.chinese === "verified" && version && testedVersions[id] &&
      version.replace(/^v/, "") !== testedVersions[id]) {
    // The official catalog is fetched live. A newer release keeps its
    // usefulness label, but its translation is not yet verified for this UI.
    return { ...known, chinese: "pending", outdated: true };
  }
  return known;
}

const chineseNames: Record<string, string> = {
  aircraft_list: "飞机列表", analog: "模拟 FPV", background: "背景", bfconfig: "BF 调参器",
  clock: "时钟（clock 版）", dgalants_clock: "时钟（dgalants_clock 版）", crashtest: "崩溃测试",
  maxde_doom: "Doom", backpack: "ELRS 背包", fwdump: "固件转储", lookup: "抬头提醒",
  network: "网络", osd_fonts: "OSD 字体", overlap: "OverLap", pcdisplay: "PC Display",
  qol: "体验优化", raw_stream_unlocker: "RAW 码流解锁器", realview_wide: "宽屏 Real View",
  screencast: "屏幕投送", snow: "雪景", sounds: "音效", riebart_stereodoom: "StereoDoom",
  template: "模板", themes: "主题",
};

export function pluginChineseName(id: string): string {
  return chineseNames[id] ?? id;
}

export function guideIds(chinese?: ChineseState, fit?: UserFit): string[] {
  return Object.entries(guide)
    .filter(([, value]) => (!chinese || value.chinese === chinese) && (!fit || value.fit === fit))
    .map(([id]) => id);
}
