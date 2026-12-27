<p align="center">
  <img src="./docs/images/logo.svg" width="112" height="112" alt="拾光图标：蓝色圆角底上的白色光芒与小光点">
</p>

# 拾光截图

> 拾起一点光，随手解决一件小事。

「光点」图标用白色光芒与小光点呼应「拾光」，蓝色圆角底保持简洁、轻盈。它不绑定截图功能：拾光目前从截图开始，未来希望成为常驻电脑的日常小工具集合。

常驻 Windows 通知区域的截图工具：全局热键呼出，框选后就地标注，按 **Enter** 复制、**Ctrl + S** 另存 PNG。

**Omarchy / Hyprland（Linux）** 提供[原生区域截图入口和快捷键示例](docs/linux.md)。拾光直接通过 Wayland 冻结一个显示器，在覆盖层中框选、调整、标注，按 **Enter** 复制或 **Ctrl + S** 另存 PNG，不调用外部截图、标注或剪贴板程序。需 GTK 4.14+ 和同时支持共享内存取屏与 Layer Shell 的 Wayland 合成器；一次截取一台未旋转的显示器，不支持跨屏拼接。下文托盘和默认全局热键仅适用于 Windows。

本次源码增加了可选的[跨设备共享](docs/sharing.md)：Windows 设置/托盘、Mac 菜单栏和手机应用中的「传输」都是原生入口。Win/Mac 电脑互传最终截图和复制的文件，Android/iOS 可在前台收取、导出，也可主动粘贴、选择或从其他应用导入图片和普通文件发给电脑。电脑复制文件只登记本机路径；双方在线后才打开源文件流式投递，已删除或移走就无法发送。没有稳定路径的截图和手机导入才保留副本。已配对局域网不设单文件大小上限，公网直连和中继仍限每项 32 MiB。首次默认关闭，无需扫码；平台打包和实机验证范围见指南。

Windows 截图功能：

- 托盘常驻、全局热键，不打断当前窗口；完成或取消后仍可复制或另存最近一次结果。
- 可在设置中选择是否随当前用户登录 Windows 启动，默认关闭。
- 框选后直接标注：矩形、圆、椭圆、三角形、菱形、箭头、画笔、文字与颜色，支持撤销、重做。
- 复制或另存为 PNG；绝不覆盖同名文件，失败时编辑内容保留，可重试。
- 跨屏与混合 DPI 按物理像素裁剪；快捷键可在设置中更换，写入当前用户配置。

## 三步上手

1. 启动 `shiguang.exe`，图标出现在通知区域（可能折叠在「^」中）。
2. 按 **Ctrl + Shift + S** 或右键托盘图标选「区域截图」，左键拖选，松开即锁定。
3. 标注后按 **Enter** 复制、**Ctrl + S** 另存，或按 **Esc** 放弃。

## 快捷键

| 按键 | 作用 |
| --- | --- |
| **Ctrl + Shift + S** | 全局区域截图，可在设置中更换 |
| **Enter** | 文字录入时把文字加入截图；其余情况复制整张截图 |
| **Ctrl + S** | 另存为 PNG（文字录入框外） |
| **Esc** | 放弃本次编辑；录入新快捷键时取消录入 |

## 界面设计稿

![截图标注设计稿：蓝色选区、纵向形状菜单和工具栏右侧的红叉与绿勾](docs/images/selection-toolbar-icon-actions.png)

框选后，工具栏默认贴在选区右下方。点形状按钮展开带中文名称的列表；点红色 **×** 放弃本次截图，点绿色 **✓** 复制并完成。按钮只显示图标，悬停时显示操作说明。

![设置窗口设计稿：横贯顶部的统一标题栏含光点图标与「拾光截图 · 设置」，左侧为「常规」「软件更新」导航与托盘状态，右侧展示常规页的快捷键与登录启动设置](docs/images/settings.png)

两张均为设计稿，**不是 Windows 运行截图**。设置图展示常规页布局；软件更新页位于左侧「软件更新」分组中，包含更新通道、自动下载与更新状态。当前源码已接入自动更新；公开下载包能否自动更新仍取决于签名发布，Windows 实际更新链尚待验收。首次启用时需手动安装支持更新的整套便携包。

## 下载与文档

[滚动开发版 dev-latest](https://github.com/ToolDream/shiguang/releases/tag/dev-latest) · [正式版及历史发布](https://github.com/ToolDream/shiguang/releases)

在 Release 的 **Assets** 里按系统选一个包，核对发布说明中的版本、提交和 SHA-256。新流水线的开发版、正式版和 Actions 构件内使用以下文件名；旧发布可能仍带版本号或只有 Windows 包。

| 系统 | 下载文件 |
| --- | --- |
| Windows x64（完整解压） | `shiguang-windows-x64.zip` |
| Omarchy / Arch x64 | `shiguang-omarchy-arch-x64.pkg.tar.zst` |
| Ubuntu / Debian x64 | `shiguang-ubuntu-debian-x64.deb` |
| Linux x64 便携版 | `shiguang-linux-x64.tar.gz` |

Linux 需 GTK 4.14+ 和同时支持共享内存取屏与 Layer Shell 的 Wayland 合成器（如 Hyprland），仅手动更新。详见[安装、校验和桌面要求](docs/linux.md#下载与安装)。

[使用指南](docs/usage.md) · [环境与构建](docs/build.md) · [测试与验收](docs/testing.md) · [构建与发布流水线](docs/release.md) · [MIT 许可证](LICENSE)
