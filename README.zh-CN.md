# tinkerglass 中文网页版（社区非官方）

这是 [tinkerglass 上游仓库](https://github.com/tinkerglass-org/tinkerglass) 的独立中文前端分支，当前基于上游 `main` 的提交 `04ac06e`（2026-12-19）。它不是 DJI、tinkerglass 原作者或维护者的官方产品。

本次范围是**网页端汉化**。G3 眼镜里的 tinkerglass 控制台、插件自己的眼镜端界面、插件网页控制面板和插件设置项的完整本地化，留到选定插件后逐个处理。

## 已经完成

- 首页、关于页、插件目录、插件详情页以及 `/app/` 连接、安装、进度、概览、开发者面板等界面的中文显示。
- 连接提示、固件警告、开机自启状态、安装/更新/降级/卸载提示、错误说明、悬浮提示、无障碍标签、页面标题等动态内容。
- 当前公共目录里 24 张最新版插件卡片的中文名称、简介、详情、声明行为；这是 2026-12-20 的快照。来源和译文分别在 `localization/catalog/source.json`、`localization/catalog/zh-CN.json`。
- PWA 的 `lang` 和说明文字中文化。

### 做法和边界

中文层只替换页面上的显示文字。上游 Svelte 页面、CSS、路由、WebUSB/ADB 连接、安装计划、文件校验、签名/证明验证、兼容性检查、回滚和权限逻辑都没有改动。因此布局与操作流程保持上游原样，也不会因为翻译而放宽安装检查。

以下内容有意不翻译：命令与代码块、眼镜和本机日志原文、版本号、哈希、插件 ID、仓库地址、作者名、许可证名称、平台/硬件标识。未收录的新文字自动保留英文；这比用旧译文覆盖新内容更安全。完整浏览器翻译不会读取或修改眼镜上的插件字节，本分支也不做这件事。

## 本地预览

`host/web/build/` 是可直接部署的静态站点（本地构建会创建，`.gitignore` 已忽略）。在仓库根目录运行本地服务后打开 `http://127.0.0.1:4173/app/`：

```sh
python -m http.server 4173 --bind 127.0.0.1 --directory host/web/build
```

也可以使用任意支持静态托管和 `_redirects` 回退规则的服务。真实安装仍需 Chrome/Edge、HTTPS（或 localhost）、兼容的 G3 固件和 USB 连接；本次没有在实机上安装或改动任何眼镜。

## 重新构建

需要 Node.js 24+、pnpm，以及一个与当前上游提交匹配的 core-only 安装包。仓库保留了上游构建流程：

```sh
pnpm install --frozen-lockfile
pnpm exec tsx --test host/web/test/zh-cn.test.ts
pnpm typecheck
# 有 Android NDK 时：
./tg dev build --core-only --no-cache
./tg web --build --bundle="$(ls out/tinkerglass-*.zip)"
```

本工作副本用官方开发站在基线提交 `04ac06e` 上构建的 core-only 包完成静态构建；该包只被 `.gitignore` 忽略，不随源码提交。用于汉化的显示层不修改这个安装包。

## 目录

| 路径 | 用途 |
|---|---|
| `host/web/src/lib/zh-cn/index.ts` | DOM 中文显示层：文本节点、页面标题、提示与 aria 标签；不改应用状态 |
| `host/web/src/lib/zh-cn/ui.json` / `app.json` | 人工校对的中文词条（静态界面、动态界面、错误和进度） |
| `host/web/src/lib/zh-cn/rules.ts` | 带版本号、数量、路径等变量的句子规则 |
| `host/web/src/lib/zh-cn/catalog.json` | 由审核过的插件元数据译文生成的运行时词表，**不要直接手改** |
| `localization/catalog/` | 插件元数据英文快照与中文译文，是生成 `catalog.json` 的源 |
| `scripts/i18n/` | 构建/检查词表、浏览器审计和同步上游的脚本 |
| `host/web/wrangler.zh-cn.jsonc` | 独立 Worker `tinkerglass-cn`（免费 `workers.dev` 地址或自绑域名） |
| `.github/workflows/zh-cn-site.yml` | 每 30 分钟尝试合并上游、重新构建；有 Cloudflare 密钥时自动部署 |

只改了四个上游文件来接显示层：`routes/+layout.svelte` 启动观察器、`app.html` 的 `lang`、`manifest.webmanifest/+server.ts` 的中文说明、`package.json` 的检查脚本。其余都是新增文件，合并上游的冲突面很小。

## 同步官方更新

先确认 Git 里有一个指向官方仓库的远端（通常是 `upstream`）：

```sh
git remote add upstream https://github.com/tinkerglass-org/tinkerglass.git
pnpm zh:sync                       # 拉取并合并 upstream/main
# 若只想查看差异，不合并：
node scripts/i18n/sync-upstream.mjs
```

有自己托管平台的构建者也可以直接用推送的 GitHub 仓库运行 `.github/workflows/zh-cn-site.yml`。它每 30 分钟检查上游，合并、安装依赖、运行中文层测试和类型检查，再从上游源码构建 core-only 安装包与中文站点。若在仓库 Secrets 中设置 `CLOUDFLARE_API_TOKEN`、`CLOUDFLARE_ACCOUNT_ID`，构建后会部署到免费的 `tinkerglass-cn` Worker；没有密钥时只上传可下载的 `site` artifact。

**关于“全自动翻译新文字”**：同步、重建和部署是自动的；译文来自人工维护的词表。上游以后新增或改写的句子若没有对应译文会先显示英文，待补进词表后下一次构建生效。目前没有接第三方机器翻译账号或密钥，不应把自动更新描述成“所有新文案已经自动准确翻译”。

插件目录默认仍调用上游的公共目录 API `https://api.tinkerglass.org`。前端页面、域名来源和静态资源独立托管；要实现目录后端也完全独立，在构建时把 `VITE_TG_MOD_PROXY` 指向自己的代理即可（上游仓库带有代理实现）。

## 自托管到免费地址

不想买域名、不想维护服务器时，使用自己的 Cloudflare 免费账号即可：

1. 把本仓库推送到你的 GitHub 仓库，按需设置上面两个 Cloudflare Secrets。
2. 工作流首次成功部署后，在 Cloudflare 控制台找到 `tinkerglass-cn` Worker 的 `*.workers.dev` 地址（或在本地登录后运行 `cd host/web && npx wrangler deploy --config wrangler.zh-cn.jsonc`）。
3. 把该地址发给其他用户；入口仍是 `/app/`。以后绑自己的域名即可，不更换域名也能一直使用免费子域名。

也可以把工作流上传的 `site` artifact 解压后，直接上传到 Cloudflare Pages 的静态托管。部署结果只是静态站点；GitHub 仓库公开保留源码才能满足 AGPL 的网络源代码提供义务。

## 验证

- `pnpm typecheck`：通过。
- `host/web` 的 `svelte-check --tsconfig ./tsconfig.json`：0 错误，0 警告。
- `host/web/test/zh-cn.test.ts`：5/5 通过，覆盖词条、动态占位、可选参数、插件元数据与错误说明。
- 真实浏览器（Edge headless）审计：`/`、`/about/`、`/app/` 及连接、安装、进度、概览、开机自启暂停、更新、错误、断开等 21 组上游演示状态中没有非专有名词的未译界面文案；`/mods/` 与详情页用真实上游目录快照渲染 24 张卡片，残余英文均为作者名、URL、版本号、标识符或保留的品牌名。
- 本机完整 `pnpm test` 不能在 Windows 上全绿：上游的 `host/core/test/schema.test.ts` 用 POSIX 路径正则匹配 Windows 反斜杠，另有代理测试在 Windows 临时目录清理时报 EPERM；失败与本次中文层文件无关。需要完整门禁时在 Linux CI 运行。
- 没有 G3 实机验证；本次没有更换设备 bundle，也没有修改其安装逻辑。

## 许可

继承上游的 AGPL-3.0-or-later。必须保留上游的 `LICENSE`、`NOTICE` 与页面中的归属（包括 toolya 的署名）；修改后的源码在网络提供服务时也必须向用户提供。本项目与 DJI 无关联，也未获 DJI 或 tinkerglass 原作者的授权或认可，不应使用官方标识暗示授权关系。
