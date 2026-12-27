# Omarchy / Hyprland 原生区域截图

`./build/shiguang` 一次启动完成一次截图。拾光直接通过 Wayland 冻结画面，在同一覆盖层显示选区和工具栏，自己绘制、编码和复制图片。无需其他截图、标注或剪贴板命令。全局快捷键由 Hyprland 管理，拾光不修改桌面配置，也不启动设置、更新或传输服务。

## 下载与安装

新流水线发布后，从 [dev-latest](https://github.com/ToolDream/shiguang/releases/tag/dev-latest) 或[正式 Release](https://github.com/ToolDream/shiguang/releases) 下载。仅支持 **Linux x86_64**；历史发布不补包。新版本的三种包使用固定文件名，旧发布可能带版本号。认准说明中当前提交对应的完整文件名和 SHA-256，滚动切换时不要下载以 `.staged` 或 `.previous` 结尾的文件。若缺失或哈希不符，刷新发布页后重试，不要安装。Actions 的 `shiguang-linux-x86_64` 构件解压后可在原目录执行 `sha256sum -c linux.sha256` 校验全部三包。

包格式不代表桌面兼容性。运行需要 GTK **4.14+**（含 Wayland 后端）、glibc **2.35+** 和支持共享内存取屏及 Layer Shell 的 Hyprland 会话。三种发布包都已静态链接 gtk4-layer-shell，无需单独安装它。打包基线为 Ubuntu 24.04；Debian 12、Ubuntu 22.04 的默认 GTK 太旧。普通 GNOME、KDE 或 X11 会话不能靠安装依赖获得这套取屏协议。中文显示还需中文字体。

在空目录中只下载所选文件，把 `包文件名` 替换为完整文件名，先将输出与 Release 说明逐字符比对，再选择对应的一种安装方式：

```sh
sha256sum 包文件名

# Omarchy / Arch
sudo pacman -U ./shiguang-omarchy-arch-x64.pkg.tar.zst
# Debian / Ubuntu：由 APT 解析本地包依赖
sudo apt install ./shiguang-ubuntu-debian-x64.deb
# 免安装：不附带系统库，先用 ldd 排查缺库
tar -xzf ./shiguang-linux-x64.tar.gz
ldd -r ./shiguang
./shiguang
```

新包内的 `BUILD-MANIFEST.json` 记录版本、完整源码提交、Leaf 提交和程序 SHA-256。便携版解压到空目录后查看同级文件；包管理器安装后查看 `/usr/share/shiguang/BUILD-MANIFEST.json`，程序位于 `/usr/bin/shiguang`，下文构建路径替换为 `shiguang` 即可。

Linux 没有内置更新，也未添加软件源；更新时重新下载、核验并安装。开发包版本为 `0.r<源码序号>.g<短提交>`，正式包去掉 tag 的 `v`，包修订号为 `1`；切换通道前请核实包管理器的版本提示。

## 构建

- Linux x86_64、Git、tar、Bash、Nim 2.2.6 或更高版本（CI 固定为 2.2.6）、GCC、pkg-config、GTK 4.14+（含 Wayland 后端）、Cairo、Pango、Wayland 1.20+ 客户端开发文件及 `wayland-scanner`。测试还使用 Wayland 服务端库。Arch 对应包包括 `base-devel git nim gtk4 cairo pango wayland`。中文显示需要中文字体。
- Linux 与 [Windows 构建](build.md) 共用固定的 [Leaf f6678ee](https://github.com/SatoriTours/Leaf/commit/f6678ee55f3a028e384a9980b218376b89b58712)。脚本从本地 Git 仓库（默认 `../leaf`）只读导出该提交的 `src/` 和 `LICENSE`，不需要切换分支。
- Arch 只构建本地程序时可直接使用系统包 `gtk4-layer-shell`（1.3.0+），不设置 `GTK_LAYER_SHELL_DIR`，运行 `scripts/build_linux.sh`。脚本用 `ldd` 检查该库先于 `libwayland-client` 加载。
- Ubuntu 24.04 没有该库的发行版包。发布构建和 `--test` 使用固定的 [gtk4-layer-shell 1.3.0](https://github.com/wmww/gtk4-layer-shell/commit/1c963c51514581c41b9bdae08cdf69171265cdda) 源码，需 Meson、Ninja、Python 3、`wayland-protocols` 及 Wayland 服务端开发文件。构建只写入本地 `build/`，不安装该库。
- [协议 XML](../src/wlr-screencopy-unstable-v1.xml) 来自 [Hyprland 250940b](https://github.com/hyprwm/Hyprland/blob/250940bc9dee84270f53a61281c26f0b3148ab39/protocols/wlr-screencopy-unstable-v1.xml)，保留原版权和许可。构建时生成协议代码，不下载 SDK 或安装系统依赖。

在仓库根目录执行。相邻 Leaf 已包含固定提交时跳过前两行，否则使用一个**新目录**：

```sh
gh repo clone SatoriTours/Leaf ../leaf-linux
export LEAF_DIR=../leaf-linux

# 已有该提交源码时仅设置 GTK_LAYER_SHELL_DIR；否则用新目录解包。
export GTK_LAYER_SHELL_DIR="$PWD/../gtk4-layer-shell-1.3.0"
mkdir "$GTK_LAYER_SHELL_DIR" &&
  gh api repos/wmww/gtk4-layer-shell/tarball/1c963c51514581c41b9bdae08cdf69171265cdda |
  tar -xz --strip-components=1 -C "$GTK_LAYER_SHELL_DIR"
scripts/build_linux.sh --test
scripts/build_linux.sh
```

## 截图

```sh
./build/shiguang                    # 默认选择 GTK 列表中的第一个显示器
./build/shiguang --output DP-1      # 指定接口；请换成实际名称
```

1. 在冻结的全屏画面上拖选。边缘与八个把手可调整大小，按住 **Alt** 在框内拖动可移动选区。标注锚定原图坐标，选区外的内容不导出。
2. 选区右下方的图标栏从左到右是**形状、箭头、自由画笔、文字、颜色、撤销、重做、保存、取消、复制并完成**。悬停查看名称；没有可撤销或重做的标注时对应按钮变灰。空间不足时工具栏移到选区上方或内部，窄屏可紧凑换行。
3. 点击形状或颜色时，主栏保留，旁边展开竖排形状菜单（矩形、圆形、椭圆、三角形、菱形）或六色色盘（红、蓝、绿、黄、深色、白）。点选后收起；再次点同一按钮也可收起。文字在点击处输入，回车确认。**Ctrl + Z** 撤销标注，**Ctrl + Y** 或 **Ctrl + Shift + Z** 重做。
4. **Enter** 或**绿色对勾**将 PNG 交给 GTK 原生剪贴板并关闭窗口。Wayland 由数据源响应粘贴请求：拾光释放冻结桌面，仅保留导出的 PNG，等剪贴板换主后退出。终端启动时进程可能暂时不返回；不要在粘贴前强行结束它。
5. **Ctrl + S** 或保存图标打开路径输入框。输入已有目录下以 `.png` 结尾的绝对路径，回车确认。成功后关闭，已有同名文件或符号链接不会被替换。失败保留编辑结果，可改名重试。**红叉**放弃截图。**Esc** 可取消正在进行的文字输入、路径输入或选区调整，其余时候放弃截图。
6. 旧快捷键中的 `--annotate` 与无参数启动等效，不再需要额外的标注步骤。

## 可选快捷键

先用 `omarchy menu keybindings --print` 检查现有绑定，选择空闲组合并替换绝对路径。Omarchy 4.6 可在[用户配置](https://github.com/basecamp/omarchy/blob/v4.6.1/config/hypr/bindings.lua) `~/.config/hypr/bindings.lua` 手动添加：

```lua
o.bind("SUPER + SHIFT + PRINT", "拾光截图", "/absolute/path/to/shiguang/build/shiguang")
```

仍用旧版 Hyprland 的 `bindings.conf` 时改用下面一行，不要同时配置：

```ini
bind = SUPER SHIFT, Print, exec, /absolute/path/to/shiguang/build/shiguang
```

## 显示器和验证边界

- 运行需 Wayland 会话、`wl_output` v4 接口名以及合成器允许的 `zwlr_screencopy_manager_v1` 共享内存取屏。合成器还须提供 `zwlr_layer_shell_v1`。拾光先取屏，再在同一显示器建立名为 `shiguang-screenshot` 的 overlay 层，覆盖面板、不预留桌面空间，截图期间独占键盘。目标屏断开或合成器关闭覆盖层时取消截图，不转移到其他屏幕。无法建立覆盖层时退出，不回退到普通全屏窗口。
- 取屏时请求 `overlay_cursor=0`，不主动叠加指针。但有些合成器返回的帧已包含指针，建议启动前将它移到预期选区外；拾光不会猜测并擦除这些像素。缺少协议或权限、输出不存在、旋转/镜像变换或不支持的像素格式会失败退出，不回退到其他程序。
- 一次只截取一个输出，默认不跟随指针，不能跨屏拼接。通过 GTK 显示器接口名匹配 Wayland 输出，按窗口逻辑尺寸映射到原图物理像素。支持 RGB/BGR 8 位和 10 位通道的常见 32 位缓冲，10 位转换为 8 位 PNG，不保留 HDR。单帧上限 512 MiB，单边上限 32767 像素。
- `scripts/build_linux.sh --test` 使用私有 Wayland 套接字和合成帧，覆盖取屏、拒绝、选屏、坐标转换、选区、标注、历史、PNG、拒绝覆盖、复制失败重试与释放画布后从 GTK 数据提供器读取 PNG、Leaf 按钮事件与紧凑布局、菜单开合、共享图标渲染及明暗配色。覆盖层测试用上游私有合成器和真实 Leaf 窗口，验证第二屏、四边锚定、键盘独占、不占位、Esc 关闭以及不发送普通顶层请求。系统剪贴板由测试替代，不访问用户桌面，不代表真实 Hyprland 或跨应用粘贴验收。
- 现场请在授权的隔离测试桌面执行 `echo "$WAYLAND_DISPLAY"`、`hyprctl monitors`，保留一个平铺窗口，对比启动截图前、截图期间和退出后的 `hyprctl clients` 位置与尺寸。用已配置快捷键和上述命令分别启动；在 `hyprctl layers` 核对目标屏的 `shiguang-screenshot`，确认截图覆盖面板、原窗口无挤压或缩放闪动。用纯测试图检查冻结、反向拖选、调整、不同缩放和非首屏位置；分别核对明暗环境下的图标、悬停、焦点、历史禁用状态和靠边菜单；逐项试形状、画笔、文字、颜色与撤销重做。分别测试关窗后在另一个应用粘贴、另存含中文和空格的新路径、拒绝覆盖后改名成功、取消不改变剪贴板和文件。确认导出仅含选区与标注，不含遮罩、把手、尺寸提示或工具栏。
