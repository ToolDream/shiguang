# 测试与验收

本文列出 C 逻辑、设置视图和 Windows 平台回归。更新服务、签名发布合同与更新助手用例由 [Windows 构建工作流](../.github/workflows/build.yml) 单独执行。命令都在仓库根目录执行（Windows 命令用 PowerShell）。

## 1. C 逻辑测试（19 项）

平台无关，Linux、macOS、WSL 或 MinGW 都可运行。裁切 3 项覆盖反向拖选、跨屏拼接、空选区与异常尺寸拒绝；编辑 8 项覆盖历史、工具栏布局、热键编码、选区边界与调整、八把手命中及窄框标注、短边对比；调色板 8 项覆盖取消和完成图标，以及主要按钮在明暗两套配色下（常态与按下）的对比度都不低于 4.5:1，并确认调色板每个字段变化都会让缓存失效。

调色板测试用到 `pow` / `fmax` / `fmin`，因此在 glibc 与 macOS 上要加 `-lm`；mingw-w64 的 `libm.a` 是空桩，math 来自 msvcrt 与 `libmingwex`，`-lm` 在 Windows 上同样可加。

~~~sh
out=$(mktemp -d)
cc -std=c11 -Wall -Wextra -Werror tests/crop_test.c src/crop.c -o "$out/crop-test" &&
  "$out/crop-test" &&
  cc -std=c11 -Wall -Wextra -Werror tests/editor_test.c src/editor.c src/crop.c -o "$out/editor-test" &&
  "$out/editor-test" &&
  cc -std=c11 -Wall -Wextra -Werror tests/ui_palette_test.c -o "$out/ui-palette-test" -lm &&
  "$out/ui-palette-test"
~~~

## 2. 设置视图合同

需要 Nim 与相邻的[固定 Leaf 源码](build.md#环境)。先用生成器检查主题头文件。用 Leaf 的 Win32 能力表检查五种设置视图：默认键帽、全修饰键组合、未注册且托盘不可用、录入中、冲突反馈。同时检查登录启动的六种视图状态。另外核对更新首屏、自动下载关闭时发现版本、下载中、就绪、检查和下载失败、通道切换、控件回调、真实设置写入失败与 96/144 DPI 布局边界。这是视图合同检查，不是 Windows 运行结果。

~~~powershell
./scripts/build_sharing_windows.ps1
nim c -r --path:../leaf/src --nimcache:build/theme-token-cache --out:build/check-theme-tokens scripts/generate_theme_tokens.nim --check
nim c -r --path:../leaf/src --nimcache:build/nimcache --out:build/settings_capabilities_test tests/settings_capabilities_test.nim
~~~

## 3. Windows 平台回归（9 项）

需 Windows x64 交互桌面。用例不改动用户剪贴板或实际启动项；`startup` 只在当前用户的临时测试键内验证默认、启停、权限失败和非自有项保留。另有 `preview`、`edit`、`save-edit` 会短暂显示遮罩，`replace` 会临时注册组合键，`settings-caption` 会临时创建设置窗口，校验 EXE 和窗口的图标资源、首次显示时外框在工作区居中，以及移动后最小化还原、关闭重开都保留位置。`update-busy` 检查忙态的重启门禁。`hotkey` 用受控菜单选择和时钟验证托盘淡出等待以及快捷键的即时路径。`edit` 验证最后一次重做使按钮禁用后，无焦点子控件的面板仍能通过 Enter 复制已恢复的像素。

~~~powershell
New-Item -ItemType Directory -Force build | Out-Null
./scripts/build_sharing_windows.ps1
windres -I src -i src/shiguang.rc -o build/shiguang-icon.o
if ($LASTEXITCODE -ne 0) { throw "拾光图标资源构建失败" }
gcc -std=c11 -D_WIN32_WINNT=0x0a00 tests/regression_win.c src/crop.c src/editor.c src/editor_win.c build/shiguang-icon.o -o build/regression_win.exe build/sharing.a -lwinmm -lntdll -lws2_32 -luser32 -lgdi32 -lmsimg32 -ldwmapi -lcomctl32 -lshell32 -ladvapi32 -lole32 -luuid -lwindowscodecs
if ($LASTEXITCODE -ne 0) { throw "回归程序构建失败" }
foreach ($case in 'save', 'hotkey', 'preview', 'replace', 'edit', 'save-edit', 'settings-caption', 'startup', 'update-busy') {
    .\build\regression_win.exe $case
    if ($LASTEXITCODE -ne 0) { throw "回归失败：$case" }
}
~~~

### 工具栏图标

C 布局回归检查常规 40 逻辑像素高的工具栏（窄屏回退到 36）、窄屏与矮屏的回退（含形状和颜色弹层遮挡及左右可用空间），以及图标在 100%、150%、200% DPI 下独立于按钮热区缩放并保持居中；Windows 回归另核对整个 40 逻辑像素格子就是 Win32 命中区，而悬停/选中底块保持内缩，形状和颜色按钮为右下角标留白；普通主题的键盘焦点用完整的细圆角环避开图标和角标，高对比度仍用系统虚线，设置导航选中条内缩 3 逻辑像素避开焦点环。`edit` 回归既发送真实 `WM_DRAWITEM` 验证绘制入口，也显式指定这三档 DPI，按对应按钮尺寸检查 4× 超采样抗锯齿与绘制回退、形状与颜色主图和普通按钮同心同尺寸、右下展开角标不遮挡主图标且两种菜单开合时一致翻转、随 18 逻辑像素图标略收的色环色点，以及资源完整性。另一个用例检查鼠标点击不绘制焦点框、Tab 移动跳过禁用项、键盘焦点四边完整和高对比度焦点提示；打开实际形状菜单，向菜单窗口发送 `WM_DRAWITEM`，检查各行中文按钮名、文字绘制区域、选中勾和主按钮展开指示。布局测试包含 800×600、200% 缩放下五行菜单避开工具栏的情形；绘制用例须在 Windows 上运行，不替代视觉验收。图标变更可在任意平台先校验生成一致性：

~~~sh
python3 scripts/generate_toolbar_glyphs.py --check
~~~

## 4. 现场验收清单（人工）

以下项目依赖真实桌面环境，自动化不覆盖，需人工核对。

1. 用左上方副屏、100% / 150% 混合 DPI 和错位布局截图动态窗口，核对冻结画面、跨屏物理尺寸与 PNG 空洞；改变布局或 DPI 应取消当前截图。启用 Windows 菜单选择淡出时，从实际托盘菜单点「区域截图」，选区覆盖原菜单位置，核对导出图像没有残留菜单文字，再用全局快捷键对照。
2. 在屏幕中部、底部、贴边和全屏选区检查工具栏下贴右对齐、翻上、内侧回退；点击图标周围的按钮留白，确认形状列表展示五行中文标签、当前项高亮带勾，颜色弹层仍可用，窄屏仍能触达取消、复制和保存。核对红叉不改变剪贴板，绿勾复制并退出，两者均无按钮文字。在 100%、150%、200% DPI 的浅色、深色和高对比度主题下检查图标，确认细描边清晰、形状主按钮与弹层等大、角标和色点轮廓不重叠，选中、禁用、悬停和键盘焦点可辨。用 Tab / Shift+Tab 聚焦形状与颜色，鼠标点击同一按钮、移开、收起或选完后无残框，再用键盘确认焦点环可重现。
3. 绘制五种形状、箭头与自由线条，录入中文并检查颜色和导出像素；核对撤销、重做可用态。用 Ctrl+Z 撤销标注，鼠标点击最后一个可重做项，等重做按钮禁用后直接按 Enter，核对复制的图像保留已恢复的标注。中文输入时 Enter 与 Ctrl+S 不触发导出。复制后实际粘贴，退出后再粘贴。
4. 预置剪贴板文本与上次截图，检查拖选、空拖、编辑中 Esc 均不替换这两项；取消另存、抢占同名文件、占用剪贴板后确认编辑保留且可重试；另存对话框期间改变布局或 DPI 应取消本次截图且不生成 PNG，托盘另存仍可用。
5. 两次启动只出现一个通知区域图标；从托盘首次打开设置时，确认窗口在所属显示器工作区居中、没有从左上角跳动；拖动后确认最小化还原、关闭重开都保留位置。检查窗口与托盘图标、菜单、键帽、「更改」/「重新录入」及标题栏的「最小化」「关闭」；录入冲突键保留旧值并说明原因，录入可用键后重启核持久化，最后从托盘退出。
6. 打开登录启动，关窗重开及退出后重启应用，确认登记状态；关闭开关检查登记移除。核启动命令的引号与后台托盘行为；只有真实重新登录才算验证 Windows 自动调度，不为此注销共享测试机。

7. 用 Windows 100% 和 150% DPI、明暗及高对比度主题打开设置，检查常规/软件更新布局、窗口/托盘/资源管理器图标和所有键盘可达控件；用发布签名的测试包检查版本、上次检查、通道、下载状态及两个重启入口，验证忙时拒绝并保留工作、普通退出不安装。静态设计稿和交叉编译结果不能代替这一现场确认。

## 实测结果

以下是引入自动更新之前的历史现场记录（内部快照 r6/r7），不能作为新设置和更新链的验收依据。

- 本机（非 Windows）：裁切 3 项与编辑 3 项在 ASan/UBSan 下通过；快捷键和登录启动视图各 5 项通过能力合同检查；调色板 3 项（本轮新增）在本机实跑通过，明暗两套配色的对比度为 8.66:1 / 7.41:1 / 7.14:1 / 5.64:1。
- Windows 单屏远程桌面：r6 快照的 7 项回归全部退出码 0；随后的 r7 快照补齐 `startup`，8 项回归同样全部退出码 0（应用 SHA-256 `230cded2a5cf458fce0e808f499e01c20da507c385bd84f855e4de120dfe73d`，回归程序 `bd04e944c9d9c8609015d59a0abcc4ebea503c0a9abf01a2f158d9f0329d1564`）。
- 同一会话的实际应用：从托盘打开设置，键帽、「更改」与标题栏按钮可用，最小化后可还原，「关闭」只隐藏并可再次从托盘打开；录入已被占用的组合时保留原快捷键，按钮变为「重新录入」并显示「ⓘ 新组合键已被占用，仍使用 Ctrl + Shift + S。」；Esc 可取消录入；UIA 点位探测能命中「最小化」「关闭」「更改」「退出拾光」，但该会话的无障碍树遍历失败（MSAA 返回 `0x80004002`，UIA 报 `Unexpected caption`），键盘焦点与悬停效果以现场截图留存。
- 退出应用后，在另一程序中粘贴得到 537×199 图像。快捷键持久化路径本轮未改，沿用前序实测（重启后键帽与全局热键仍为所设组合）。
- 另存与 PNG 导出逻辑本轮未改，沿用同一导出逻辑的前序实测：重定向盘与本地磁盘 PNG 均可解码（415×199、419×197），同名目标不被覆盖（34 字节原文件保留）。

## 限制

以上只在单屏远程桌面会话中验证：多屏、混合 DPI、错位布局与窄屏工具栏需在真实硬件上核对，中文输入法组字与五种形状、箭头的实际绘制仍未验证。这些结果不构成对全部硬件、显示配置或其他重定向实现的兼容性结论。

跨设备协议、原生传输界面、旧网页兼容测试、Android 包校验与现场互通清单见[跨设备共享](sharing.md#验证边界)。

共享改动的 Windows 构件关卡沿用现有工作流：校验最终待发布 ZIP 的更新格式、清单和逐文件散列，再从解压目录实启 EXE，通过其托盘菜单选择「传输…」，检查同进程设置窗口是否显示「我的设备」入口，并核实打开传输页没有启动 TCP 监听。现场升级仍需从受支持旧版本执行真实更新；未运行该快照的 Actions 时，这些关卡不是已通过证据。

## Apple 自动构建关卡

`build-apple` 在 `macos-15` 上用 Xcode 16.4 和 Go 1.27.4 调用 `scripts/build_sharing_apple.sh`，分别为 macOS 和 iPhone 设备 SDK 构建未签名的 Release 应用。脚本检查两个应用及内嵌 `ShiguangImport.appex` 的可执行文件和目标架构，并核对扩展类型、主应用和扩展 Info.plist 中展开的 App Group 一致。随后运行导出 PNG 像素测试和独立命名粘贴板测试，不触碰通用粘贴板。

开发版和正式版发布都要求 Windows、Linux、Apple 与 Android 四个关卡成功，非主分支推送只验证，不发布。Apple 作业不上传安装包，不启动模拟器。未签名构建不验证签名后的 App Group 授权、系统分享表单、全局快捷键或屏幕录制权限，这些仍需在对应设备上实测。

## Android 自动构建关卡

`build-android` 在 `ubuntu-24.04` 上用 Go 1.27.4、JDK 21 和 Android platform 36 / build-tools 36.0.0 / NDK 28.2.13676358，先运行 `TransferModelTest` 与 `DocumentCopyTest` 轻量 JVM 回归，再调用 `scripts/build_sharing_android.sh` 构建并检查未签名 arm64 APK。独立构件保留 14 天，仅含未签名 APK 与 SHA-256 校验，不签名，不进入 Release，下载入口见[发布流水线](release.md#android-arm64)。未签名构建与包结构检查不替代真机安装、系统选择器或传输验收。

## 离线路径与局域网大件

在 `sharing/` 执行 `SG_TEST_LARGE=1 go test -timeout 120s -v ./engine -run 'TestLarge|TestPathDelivery|TestNoVisible|TestReplacedDuring|TestSteadyProgress'`。测试检查临时盘至少 2 GiB 空闲，分块生成两份不同的 257 MiB 以上文件，检查桌面离线发件箱只有元数据、重开后双向接收并流式比对导出内容；输出 Go 总分配字节。2/4 GiB 以上的长度只用待发记录和协议帧元数据检查，不传输巨型内容。

两进程 C ABI 测试：按 [共享指南](sharing.md#验证边界) 构建 Linux 共享库后，在仓库根目录运行以下命令（需要网络命名空间、Go、JDK 和至少 3 GiB 临时盘）。两端同时在线前各自真正退出过；Android 文档复制器在 24 MiB JVM 堆中从导出路径保存并验证大件。不替代真机选择器、授权和系统保存现场验收。

```sh
classes=$(mktemp -d)
javac -d "$classes" clients/android/java/org/shiguang/share/DocumentCopy.java tests/DocumentCopyTest.java
SG_TEST_LARGE=1 SG_DOCUMENT_TEST_CLASSES="$classes" python3 tests/sharing_mobile_hosts.py /absolute/libsharing.so
rm -r "$classes"
```

满 128 项、候选验重和旧桌面索引升级的定点回归：在 `sharing/` 运行 `go test -race -timeout 90s -run 'TestIndependentRepeated|TestCeiling|TestDesktopLegacyCapacity|TestFullInboxConcurrent|TestMetadataOnly|TestUpgradeMixed' ./engine`。覆盖匹配/不匹配、确实存在的收件内容、不同设备并发、反向投递与公网预算。

`tests/SafExportTest.java` 使用 Robolectric API 28 的 Android 框架 FileSystemProvider，在临时目录执行真正的文件写入、重命名和删除，注入输出流写/刷新/关闭失败。设置 `SG_SAF_LARGE=1` 并预留至少 1 GiB 临时空间，可增加单项 257 MiB+ 导出和摘要比对。仅用于宿主验证，不代表真机系统选择器和 OEM 授权已实测。


原生传输定点回归使用固定 Leaf 源码运行 `nim c -r --path:../leaf/src tests/transfer_view_test.nim`。检查日期分组、收件详情与快速保存入口、密钥输入边界和逐目标操作。设置能力测试覆盖 96 和 144 DPI 下的五条首屏与滚动区域。Windows 上可使用独立的 `tests/transfer_flow_win.nim` 测试宿主加载合成收件目录，检查生产视图、缩略图及 Windows 保存窗口。真实暂停与继续由共享引擎的 `TestNativePauseDeliveryResendsOnlyTheSelectedTarget` 测试连接覆盖。

Android 的 `tests/TransferModelTest.java` 可在 JVM 与 `TransferModel.java` 一起编译运行；`tests/InboxFormTest.java` 用 JUnit 4 / Robolectric API 28、35 运行真实表单和文件行（仅替代 JNI，对乱序回调有受控延迟）。系统选择器、真实托盘、设备交互和视觉效果各需现场核对。
