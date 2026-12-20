# G3 中文版首轮实机测试

这一轮只给你自己的 G3 验证，**不要公开发布或把测试包当作官方签名版本**。网页端汉化仍在；本轮新加入了 G3 上的设备端中文显示。没有在真实 G3 上运行过，最终效果由实机测试确认。

## 首轮包含什么

- tinkerglass 控制台：主页、插件、日志、系统四个页面，按钮提示、设置/确认界面、动态说明和状态卡。
- 七个插件的控制台页面和菜单：飞机列表、背景、网络、OSD 字体、PC Display、屏幕投送、音效。
- tg_ui 公共中文显示层：约 200 条设备端界面词条、287 个非 ASCII 字形；五个字重/字号图集的汉字覆盖已做完整性检查。中文用的是随源码附带的 Noto Sans SC（OFL）。
- 未包含：Analog FPV 的自定义频道/快捷栏页面、其余第三方或官方扩展插件、插件自己的网页控制面板、配置项的长帮助文字。日志正文、版本号、哈希、路径等技术内容也保持原文。
- “PC Display”、Doom/OverLap 等产品名保留原文；其余插件名、配置项标签和选项以中文显示。

## 最安全的路线：先在 RAM 里试用

以下命令在仓库目录 `tinkerglass-cn` 中运行。需要你已在该电脑安装此仓库的 pnpm 依赖（`pnpm install --frozen-lockfile` 已做过）。

```powershell
pnpm tg web --bundle="..\deliverables\tinkerglass-cn-g3-test.zip"
```

它会启动本地测试站 `http://localhost:5173/app/`。用 Chrome 或 Edge 打开。这个 ZIP 是“核心 + 七个汉化插件”的**完整测试 bundle**，只用于本地服务器；不是后面要公开的 core-only 静态站。

1. 打开 G3，用能传数据的 USB-C 线连接电脑。准备条件与官方一致：目标固件 `01.00.1600`；Windows 如从未连接过眼镜，需要按官方说明用 Zadig 给 Interface 4 装 WinUSB。
2. 在页面点“连接”，选择你的 G3。连接成功后会看到“准备安装”的插件列表；应显示飞机列表、背景、网络、OSD 字体、PC Display、屏幕投送、音效七项。默认只勾选背景、PC Display、音效；想一起测试就把七项都勾上。
3. **第一次点“直接试用（重启后失效）”**。这是上游的临时/RAM 安装：不会写入持久版本，重启眼镜就回到原样。先确认界面、滚轮/摇杆操作和运行正常。
4. 在 G3 上进入 `更多 → tinkerglass`。控制台应显示“主页 / 插件 / 日志 / 系统”。在“插件”页可进入七个插件的设置页；左栏 `实时` 区域在插件开启后显示中文状态与“热点 / 投送中 / 就绪”等短状态。
5. 试用无异常后，再用同一个页面点“安装”做持久安装（该按钮按上游默认的故障回滚/健康检查执行；它仍是实验性软件）。如果只想退出试用，重启眼镜即可。

### 如果 G3 上已经装有非核心插件

这时完整 bundle 页面可能按上游逻辑跳到“插件市场”，不会显示上面那份 bundle 的插件选择页。先不要在该页盲点安装。可选：

- 按上游说明先卸载现有 tinkerglass（`pnpm tg uninstall`；加 `--purge` 会连设置和数据一起删除，慎用），再回来做上述测试；或
- 使用上游支持的显式未受信任路径，以 **core-only ZIP + 逐插件 ZIP** 做试用安装（需要 USB/ADB 命令行可连到 G3）：

```powershell
pnpm tg mod apply --bundle="..\deliverables\tinkerglass-cn-core.zip" `
  "..\deliverables\g3-plugins\background-4.5.1-zh.zip" `
  "..\deliverables\g3-plugins\sounds-1.3.0-zh.zip" `
  "..\deliverables\g3-plugins\pcdisplay-0.5.0-zh.zip" `
  "..\deliverables\g3-plugins\aircraft_list-1.1.2-zh.zip" `
  "..\deliverables\g3-plugins\osd_fonts-0.4.0-zh.zip" `
  "..\deliverables\g3-plugins\network-0.3.0-zh.zip" `
  "..\deliverables\g3-plugins\screencast-0.4.0-zh.zip" `
  --temporary --allow-untrusted
```

它会先显示计划并询问确认。`--allow-untrusted` 仅因为本轮的插件是从源码重新编译的中文修订版、没有原作者的官方证明；它仍然运行上游的兼容性检查、健康检查与失败回滚，**没有改成免校验安装**。正式公开前需要设计清晰的中文修订版信任与发布方式，不能把这一步当成已解决。

## 请重点检查并反馈

- 固件版本、用的是“直接试用”还是持久安装、选了哪些插件。
- 每个界面是否缺字、出现 `?`、截断、重叠或溢出（G3 屏幕上没显示的文字在主机端预览里有时看不到边界问题）。
- 哪些地方仍是英文，截取原样文字或拍屏幕照片。
- “更多 → tinkerglass”是 DJI 原生菜单层；它的文字字体由原厂 UI 决定，本轮没有改原厂字体。如果这一层的插件名显示方框或没变中文，请单独记下来。
- 中文输入值（Wi-Fi 名称、SSID、自定义字符串）只保证中文字形集中已有的字；任意生僻字可能不在离线字形子集里。请先拿英文 SSID 做回归。
- 控制台状态页的数字是演示数据时不影响判断；真机才能确认网络、投屏、PC Display 等实际运行状态。

## 恢复

- 试用（临时）安装：`pnpm tg reboot`，或直接重启眼镜；RAM 版本消失，回到重启前的安装。
- 持久安装失败：沿用上游自动回滚；控制台“系统”页提供“停止到重启”“永久关闭”，分别对应上游原有语义。
- 想完全移除 tinkerglass：按上游文档运行 `pnpm tg uninstall`（不加 `--purge` 保留设置和数据）。
- 本轮没有改动 OTA、固件分区、升级流程或 `/system` 写入逻辑；不要手动执行来源不明的刷机命令。
