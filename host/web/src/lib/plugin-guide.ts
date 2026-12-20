// Editorial guidance for the Chinese community build. These labels describe
// the translation state and ordinary-user usefulness; they are not upstream
// maturity or trust ratings.
export type ChineseState = "verified" | "pending";
export type UserFit = "recommended" | "optional" | "avoid";
export type PluginGuide = { chinese: ChineseState; fit: UserFit };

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
  verified: "中文 · 已实测",
  pending: "中文 · 待验证",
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

export function pluginGuide(id: string): PluginGuide | undefined {
  return guide[id];
}

export function guideIds(chinese?: ChineseState, fit?: UserFit): string[] {
  return Object.entries(guide)
    .filter(([, value]) => (!chinese || value.chinese === chinese) && (!fit || value.fit === fit))
    .map(([id]) => id);
}
