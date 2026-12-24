<script lang="ts">
  import { pluginChineseName, pluginGuide } from "#web/plugin-guide.ts";
  type GuideItem = { id: string; name: string; version: string };
  let { items = [] }: { items?: GuideItem[] } = $props();
  const rows = $derived.by(() => {
    const seen = new Set<string>();
    const out: { id: string; name: string; state: "verified" | "pending"; fit: "recommended" | "optional" | "avoid" }[] = [];
    for (const item of items) {
      if (seen.has(item.id)) continue;
      seen.add(item.id);
      const guide = pluginGuide(item.id, item.version) ?? { chinese: "pending" as const, fit: "optional" as const };
      out.push({
        id: item.id,
        name: pluginChineseName(item.id) === item.id ? item.name || item.id : pluginChineseName(item.id),
        state: guide.chinese,
        fit: guide.fit,
      });
    }
    return out;
  });
  const names = (list: typeof rows) => list.map((row) => row.name).join("、");
  const verified = $derived(rows.filter((row) => row.state === "verified"));
  const pending = $derived(rows.filter((row) => row.state === "pending"));
  const recommended = $derived(rows.filter((row) => row.fit === "recommended"));
  const optional = $derived(rows.filter((row) => row.fit === "optional"));
  const avoid = $derived(rows.filter((row) => row.fit === "avoid"));
</script>

{#if items.length}
<aside class="zh-guide" aria-label="中文版安装建议">
  <h3>中文版怎么选</h3>
  <p><strong>汉化状态</strong>看它有没有完成汉化并经过对应设备版本验证；<strong>安装建议</strong>是中文站按普通用户场景给的参考，不是官方评级。</p>
  <dl>
    <dt><span class="tag zh verified">已完成汉化</span></dt>
    <dd>{names(verified)}</dd>
    {#if pending.length}
      <dt><span class="tag zh pending">还没完成汉化</span></dt>
      <dd>{names(pending)}（当前没有随站提供的中文版）</dd>
    {/if}
    <dt><span class="tag fit recommended">推荐安装</span></dt>
    <dd>{names(recommended)}</dd>
    <dt><span class="tag fit optional">非必要 · 按需</span></dt>
    <dd>{names(optional)}</dd>
    <dt><span class="tag fit avoid">普通用户不建议</span></dt>
    <dd>{names(avoid)}</dd>
  </dl>
  <p class="small">普通用户优先从“推荐安装”里选；只在特定设备、玩法或进阶需求下才看“按需”。连接眼镜后，在版本下拉框里选标“已汉化（中文版）”的版本会安装本站中文构建；选标“未汉化（英文原版）”的版本会安装官方英文构建。以前汉化过的旧版本会继续保留中文构建，可随时选回；只有本站从未汉化过的版本才显示“未汉化（英文原版）”。插件目录实时读取官方版本，官方发布新版后，旧版中文构建仍然保留，新版完成汉化前会先显示为“还没完成汉化”。官方以后新增的插件会自动出现在这里，先显示为“还没完成汉化／按需”，等待后续翻译和确认。</p>
</aside>
{/if}

<style>
  .zh-guide { margin: 18px 0 22px; padding: 16px 18px; border: 1px solid var(--line); border-radius: var(--r); background: var(--surface); }
  .zh-guide h3 { margin: 0 0 6px; }
  .zh-guide p { margin: 6px 0; line-height: 1.6; }
  .zh-guide dl { display: grid; grid-template-columns: max-content 1fr; gap: 6px 14px; align-items: start; margin: 12px 0; }
  .zh-guide dt { white-space: nowrap; }
  .zh-guide dd { margin: 0; }
  .tag { display: inline-block; padding: 2px 8px; border-radius: 999px; font-size: 12px; font-weight: 700; }
  .zh.verified { background: var(--ok-soft, #e3f3dc); color: var(--ok, #2d6a22); }
  .zh.pending { background: var(--warn-soft, #fff1cc); color: var(--warn, #7a5a00); }
  .fit.recommended { background: var(--accent-soft); color: var(--accent); }
  .fit.optional { background: var(--surface-2); color: var(--muted); }
  .fit.avoid { background: var(--bad-soft, #fde2e1); color: var(--bad, #9b2c2c); }
  @media (max-width: 650px) { .zh-guide dl { grid-template-columns: 1fr; } }
</style>
