# 拾光「传输」界面：原生设计与历史图册

当前软件的「传输」页位于应用内：Windows 从设置或托盘打开，Mac 从菜单栏打开拾光窗口，手机从拾光应用进入。详见[跨设备共享使用指南](sharing.md)。

**已确认的原生设计稿（不是运行截图）：** [桌面传输页](images/transfer-native/desktop.png) · [手机首页](images/transfer-native/mobile.png) · [点文件后查看发送去向](images/transfer-native/destinations.png)。

> **以下为旧版网页面板的历史图册。** 当时电脑浏览器和手机应用 WebView 共用本地页面。以下设计稿、浏览器渲染及模拟器截图均属于该阶段，不代表当前原生界面或其端上验收结果。

---

## 一、旧版实拍 vs 改版设计稿一览

| 对比维度 | 旧版实拍（改造前） | 改版设计稿 · 示例数据（非运行截图） | 已实现页面 · 浏览器实拍（合成队列数据） |
| --- | --- | --- | --- |
| **桌面 / 窄屏面板** | [current-panel.png](images/sharing/current-panel.png)（窄屏 Chromium，非全尺寸桌面） | [design-desktop.png](images/sharing/design-desktop.png)（桌面浏览器双栏设计稿） | 浅色：[rendered-desktop-light.png](images/sharing/rendered-desktop-light.png)<br>深色：[rendered-desktop-dark.png](images/sharing/rendered-desktop-dark.png) |
| **手机端 WebView** | [current-android-inbox.png](images/sharing/current-android-inbox.png)（真实 Android 模拟器收件箱局部） | [design-mobile.png](images/sharing/design-mobile.png)（390px 手机 WebView 设计稿） | 首屏：[rendered-mobile-top.png](images/sharing/rendered-mobile-top.png)<br>长图：[rendered-mobile.png](images/sharing/rendered-mobile.png) |
| **发送队列可见性** | 仅顶部汇总「发送箱 N 项」，看不到单个文件发往哪台设备或进度 | 按文件分组显示每台目标设备的独立状态、大件进度（如 `180 MiB / 2.0 GiB`）与源失效原因 | 实装 7 种状态、未知总量 `-1`、`Device` 回退、140 字符长文件名换行与原地去重刷新 |
| **取消控制** | 无单目标取消入口 | 每条可取消投递提供独立「取消发给此设备」与行内二次确认，明示无法撤回对方已收到文件 | 实装行内二次确认、`Escape` 归还焦点与单目标 `cancelDelivery`（深色实拍含展开态） |
| **既有安全与导出** | 64 位指纹核验、仅指纹/共享密钥、中继准入派生、收件箱下载 / 系统分享导出 | 完整保留既有安全核验、授权撤销与本机下载 / `sg-export:` 原生导出入口 | 完整保留既有选择器、`download/` 及 `?native=1` 下的 `sg-export:` 原生导出入口 |

---

## 二、旧版实拍（改造前）

> 以下两张图片均为改造前真实运行截取：**非全尺寸桌面截图，也非 Mac / iOS 截图**。

<table>
  <tr>
    <th width="50%">旧版实拍 · 窄屏 Chromium 本机面板</th>
    <th width="50%">旧版实拍 · Android 模拟器 WebView 收件箱局部</th>
  </tr>
  <tr>
    <td valign="top"><img src="images/sharing/current-panel.png" alt="旧版实拍：窄屏 Chromium 本机共享面板" width="320"></td>
    <td valign="top"><img src="images/sharing/current-android-inbox.png" alt="旧版实拍：真实 Android 模拟器收件箱局部" width="420"></td>
  </tr>
  <tr>
    <td>纯基础 HTML 控件与文字列表；无视觉层级，发送箱仅显示计数，无法按文件或设备查看进度与取消。</td>
    <td>真实 Android 模拟器内 WebView 局部；显示已接收文件名、原始字节数及 <code>系统分享 / 导出</code> 链接。</td>
  </tr>
</table>

---

## 三、改版设计稿 · 示例数据（非运行截图）

> 以下两张图片为**设计预览稿（使用本地示例数据渲染）**，仅用于展示信息架构与视觉风格，**不代表真实传输或设备实测证据**；**示例状态文案以实装为准**（例如 `confirming` 在实装页面已按真实 v4 语义收敛为「未获收件确认」，按实际 `Sent/Total` 显示进度，不推断「已发完」也不虚构 `100%`）。

### 3.1 桌面浏览器本机面板（改版设计稿 · 示例数据）

![桌面浏览器本机面板改版设计稿（示例数据，非运行截图）](images/sharing/design-desktop.png)

### 3.2 手机应用 WebView 本机面板（改版设计稿 · 示例数据）

![手机应用 WebView 本机面板改版设计稿（示例数据，非运行截图）](images/sharing/design-mobile.png)

---

## 四、已实现页面 · 浏览器实拍（合成队列数据，不是设备传输凭证）

> 以下图片均由本地 Chromium 直接渲染真实 `sharing/engine/panel.html` 与 `panel.js` 截取（由 `tests/sharing_queue_browser.cjs` 注入本地合成队列数据、遵循 `panel.go` 相同 CSP），用于核查真实布局、深浅色主题、窄屏适配与状态渲染，**不是真实双设备传输凭证**。

### 4.1 桌面浅色模式（1280px Chromium 实拍）

![已实现桌面浅色模式浏览器实拍（合成队列数据）](images/sharing/rendered-desktop-light.png)

### 4.2 桌面深色模式（1280px Chromium 实拍 · 含安全取消展开态）

![已实现桌面深色模式浏览器实拍（合成队列数据）](images/sharing/rendered-desktop-dark.png)

### 4.3 手机 WebView 窄屏模式（390px `?native=1` Chromium 实拍）

<table>
  <tr>
    <th width="50%">390×844 首屏画面</th>
    <th width="50%">390px 完整长页（含收件箱「系统分享 / 导出」与配对表单）</th>
  </tr>
  <tr>
    <td valign="top"><img src="images/sharing/rendered-mobile-top.png" alt="已实现 390px 手机 WebView 首屏实拍" width="320"></td>
    <td valign="top"><a href="images/sharing/rendered-mobile.png">查看 390×4005 完整长图（rendered-mobile.png）</a><br><br><img src="images/sharing/rendered-mobile.png" alt="已实现 390px 手机 WebView 完整长页实拍" width="220"></td>
  </tr>
</table>

---

## 五、设计稿与实装重点说明

1. **同一文件对多台设备独立追踪**：例如 `录屏演示-2026-12-01.mkv` 按不透明 `FileID` 归组，可同时呈现对不同目标设备的独立状态与进度（如 `180 MiB / 2 GiB` 与「等待对方在线」）；`confirming` 仅表示「未获收件确认」，按实际 `Sent/Total` 显示（未知总量或零不虚构 `100%`），没有对端回执时不标为已收到。
2. **源失效清晰提示**：按路径登记的电脑文件在被移动或删除后显示「源文件已不可用」，说明无法继续读取，不提供虚假的断点续传提示。
3. **安全取消**：行内二次确认仅作用于当前 `(文件, 目标设备)` 投递，不影响其他文件或设备，并明确提示活动取消无法撤回对方已收到的文件。
4. **范围边界**：聚焦现有局域网 / 公网直连 / 自建中继本机共享能力，不引入任意文件浏览、云同步或虚构平台功能；界面不展示真实共享密钥。
