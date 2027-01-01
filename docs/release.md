# 构建与发布流水线

唯一工作流是 `.github/workflows/build.yml`。Windows x64、Linux x86_64、Apple 和 Android 四个 job 并行执行，开发版和正式版发布都要求四个 job 成功。Apple 保留原有 macOS、iPhone 未签名构建与单测，不发布安装包。Android 只上传未签名 APK 与 SHA-256 校验构件，不发布。

## 触发

| 事件 | 测试与构建 | 可下载构件 | 开发版预发布 | 正式版 |
| --- | --- | --- | --- | --- |
| 任意分支 push（非删除） | 完整运行 | 该 run 的 Artifacts | 仅 `main` 且成功 | 不产生 |
| 正式 tag push | 完整运行 | 该 run 的 Artifacts | 不产生 | 核实后公开 |
| `dev-` 前缀 tag push | 跳过 | 不产生 | 不产生 | 不产生 |
| 手动运行 | 完整运行 | 该 run 的 Artifacts | 不产生 | 不产生 |

`dev-` 前缀是流水线自用的机器 tag 保留名；删除事件不构建。构建 job 不做并发取消，新推送不会打断正在运行的旧 run。

## 构建 job

### Windows x64

在 `windows-2022` 上依次执行：

1. 检出本仓库，并把 Leaf 检出到 `leaf/`，核对提交确为 `f6678ee55f3a028e384a9980b218376b89b58712`。
2. `scripts/prepare_windows_toolchain.ps1` 准备并校验 MinGW-w64，`setup-nim-action` 安装 Nim 2.2.6，记录提交、完整 ref 与 ref 对象。
3. 跑 C 逻辑测试 9 项、设置视图能力检查 10 项，再以 `--path:leaf/src` 构建 `build/shiguang.exe`。
4. 跑平台回归 9 项，用 `objdump` 递归解析导入表：只接受 System32 与 api-set 中的系统 DLL，其余依赖从工具链取出随包并继续递归。
5. 构建独立更新助手并校验它只依赖系统 DLL。将程序、助手、随包 DLL 与两个清单打包为无压缩的 ZIP32。
6. 先用 Microsoft Defender 扫描待分发的文件；不通过则停止。把 zip 解到空目录，用只含 System32 的 `PATH` 启动，等待主窗口 `Shiguang.Controller` 出现后结束进程。
7. 上传构件 `shiguang-windows-x64`，保留 14 天。

### Linux x86_64

1. `ubuntu-24.04` 使用 GTK 4.14、Wayland 1.22、固定的 Nim 2.2.6（本地源码构建允许更高版本）和同一 Leaf 提交 `f6678ee55f3a028e384a9980b218376b89b58712`。用 Meson 静态构建 [gtk4-layer-shell 1.3.0](https://github.com/wmww/gtk4-layer-shell/commit/1c963c51514581c41b9bdae08cdf69171265cdda)，不依赖 Ubuntu 24.04 未提供的运行包。只缓存 APT 下载的依赖包，不缓存编译目录、分发产物或密钥。
2. `scripts/build_linux.sh --test` 验证私有 Wayland 共享内存取屏、Leaf 窗口的覆盖层协议与目标输出、选区标注、保存和复制导出；另跑发布状态机、构件异常、临时测试签名与 Windows 更新客户端解包回归。不访问桌面。
3. `scripts/build_linux.sh` 生成唯一 ELF，`python3 -B scripts/package_linux.py` 将其打成 `.tar.gz`、pacman `.pkg.tar.zst` 和 `.deb`。`python3 -B tests/linux_packages_test.py` 从三包读回同一可执行文件、版本、提交及程序摘要，验证执行位、第三方许可与 Wayland 拦截符号导出。打包检查架构、动态库和依赖，CI 另用 dpkg-deb、APT 模拟安装以及独立 Arch 容器中的 pacman 安装、重装和 `ldd -r` 检查。
4. `shiguang-linux-x86_64` 构件保留 14 天；`linux.sha256` 绑定仓库、源码提交、tag、第一父链序号、运行 ID 和三个包的 SHA-256。发布时从同一 run 下载两平台构件。联合签名前，要求 Windows `BUILD-MANIFEST.json` 的 `run` 和 `RUN_URL` 都等于由可信仓库与当前 `GITHUB_RUN_ID` 组成的运行链接。以 Linux 构建 job 输出独立核对清单摘要，重算固定集合中的全部哈希，再用单独的 `shiguang-linux/1` 域签署与 Windows 相同的源码身份及 Linux 文件清单。Windows 更新记录与 ZIP 格式不变，Linux 不接入客户端更新。

### Android arm64

`build-android` 在 `ubuntu-24.04` 上使用 Go 1.27.4、固定 JDK 21，以及 Android platform 36、build-tools 36.0.0、NDK 28.2.13676358。runner 缺组件时用 `sdkmanager --install` 按需补齐并复用已接受的 SDK 许可。先运行 `TransferModelTest` 和 `DocumentCopyTest` 轻量 JVM 回归，再调用 `scripts/build_sharing_android.sh` 生成未签名 arm64 APK 并执行包检查。独立构件保留 14 天，只含 `shiguang-android-arm64-unsigned.apk` 和 `.sha256` 校验，不签名，不进入开发版或正式版发布。下载入口：Actions → 对应运行 → Artifacts → `shiguang-android-arm64-unsigned`。

## 发布文件

开发版、正式版和 Actions 构件内，Windows 与 Linux 使用相同的包文件名，发布说明在 SHA-256 清单前列出选择方法、版本、提交和运行链接：

- Windows x64：`shiguang-windows-x64.zip`。
- Omarchy / Arch x64：`shiguang-omarchy-arch-x64.pkg.tar.zst`。
- Ubuntu / Debian x64：`shiguang-ubuntu-debian-x64.deb`。
- Linux x64 便携版：`shiguang-linux-x64.tar.gz`。

“构建运行”指向所展示版本的 Windows ZIP 中经签名验证的构建记录，而不是接手发布的运行。同提交复用 ZIP 时保留原运行链接；旧包缺少可信的本仓库 Actions 链接时省略这一行。

文件名不再代表版本。三种 Linux 包的 `BUILD-MANIFEST.json` 都记录 Leaf 提交。内部开发版本仍为 `0.r<第一父链序号>.g<提交前 12 位>`，正式版去掉 tag 的 `v`，pacman 和 Debian 包修订号仍为 `1`。旧 v1 签名只接受与该记录版本精确对应的整组历史长名，不能混用。旧正式发布只读核验，不补传或改名。

## 开发版预发布

`main` 只维护一个预发布 **`dev-latest`**。开发构建身份仍显示 `dev-<提交前 12 位>`；固定机器 tag 不是版本号。旧的仅 Windows 或带 Linux 长名的 `dev-latest` 沿用原 Release ID。迁移时旧长名资产保留到新签名和四个固定名都回读成功；同提交迁移不替换已签 ZIP。

当前、待切换和待清理记录分别保存签名。Linux 临时名在固定名后加 `.staged` 或 `.previous`，Windows 沿用 `-staged.zip`、`-previous.zip`。先上传并逐件核验暂存包，依次切换 Linux，最后切换 Windows。相同摘要的同名资产原地复用，不进入备份清理。稳定状态只保留四个分发文件。

跨提交的发布 job 串行。切换固定名、推进机器 tag 和提交发布说明前，复核远端 Release、完整资产集合、ID、状态和下载内容。遇到漂移就停止，不删除未知资产。两种发布重跑时，若当前已有 Linux 签名记录，还要逐文件比对公开说明中的 SHA-256 清单；不一致则只报错，不自动改写。
同提交重跑保留已校验的发布。机器 tag 只允许快进，不接管未知 tag/Release，也不移动正式 tag。

没有旧开发版时首次建 draft。若已有唯一的旧 `dev-<SHA>` 开发 Release，先核旧机器记录、Git tag 与 ZIP，
保持旧包可下载直到新包完成上传回读，再把**同一 Release ID** 改绑到 `dev-latest`。
旧 Git tag 仍保留，不新建第二个公开开发 Release。多个旧开发 Release 或身份不符时停止，不自动批删。
后续沿用同一 Release ID。先准备、验签并回读新包的暂存资产，再将当前包改名为备份、
将新包改为固定下载名、快进机器 tag，最后写入当前签名。读回确认后才删除旧备份。暂存/备份只为切换，
不是历史版本资产。GitHub 的这些操作**不原子**：切换时固定下载名可能短暂不存在，或下载包与旧签名不匹配。
客户端遇到不一致就拒绝安装；上一包在备份名下保留。中断后的重跑依据已签 pending 状态和实际资产归属继续；
遇到更新的 main 且 tag 尚未快进时，先逆序恢复全部旧固定资产，再清理已核实的暂存包；已快进则完成签名提交再发布更新版本，不回移 tag。
无法证明签名、资产或 tag 归属时停住并保留现场，不删除未知内容。

旧流水线与远端下载不会因本地代码改变；只有部署并成功原地迁移后才启用固定下载。
滚动 job 不删除其他 Release 或 tag。

## 正式版发布

正式 tag 必须事先存在：自行 `git tag` 并推送即可触发，流水线只接受已存在的 tag，不创建、不删除、也不移动任何 tag。发布分三步：

1. 在不可见的 draft 中保存两份签名记录，上传 Windows ZIP 和三个 Linux 包；中断后只补缺失项。
2. 用 REST 接口核对完整资产集合，按数值 ID 逐件下载核对大小和签名清单中的 SHA-256，重新验签 ZIP，回读 draft 说明。
3. 按完整 ref（`refs/tags/...`）重新解析远端 tag，要求仍指向本次构建的提交且 ref 对象未被替换，然后再核对完整资产列表，确认与实下载的 ID、大小、状态和可用摘要一致才公开；公开后再次回读。

**恢复正式 draft：只重跑原 run 的发布 job `publish-release`，复用原 Windows 和 Linux 构件。** 不要重跑全部构建；即使源码提交不变，重建也可能改变包内构建时间等内容，导致已有 draft 无法通过不可变校验。原构件过期或内容不符时保留 draft，停止自动发布。

正式包使用签名更新记录和正式 ref 对象记录绑定身份。已公开同身份版本只读核对；构建内容不同或身份不明则不覆盖。历史版本若仍匹配旧机器记录及资产可只读核验，但只读成功不代表它具有自动更新签名；不会回填旧发布。

新正式版本只接受 `vMAJOR.MINOR.PATCH`（例如 `v1.2.3`，各段最多 10 位，且没有前置零）；删除或重建 tag（ref 对象变化）不会被当成新版本。lightweight 与 annotated tag 都按完整 ref 解析。

## 自动更新发布合同

- **单一 main 更新线。** 正式和测试版都以候选源码提交在 `origin/main` 第一父链中的位置作为更新序号，从根提交开始计数。以候选提交计数，不使用发布时 HEAD、流水线编号或发布时间；同一提交重跑不变。构建和签名分别核对完整 Git 历史，不签浅克隆或不在这条链上的提交。
- **不会倒退。** 测试通道可接收更新的正式版；正式通道只接收正式版。即使旧提交后来才发布，也不会覆盖较新的安装；同提交跨通道去重，已安装正式版还要求正式 SemVer 严格增加。不支持维护分支自动覆盖较新的测试版源码。**禁止对这条更新线重写历史或换仓重建**；否则序号不再可比较，须另行设计迁移，不能自动回退到其他排序。
- **签名是发布门禁。** 构建只读取公开仓库变量 `SG_UPDATE_PUBLIC_KEY`（P-256 公钥的 `x || y`，
  128 个小写十六进制字符，不带 `04`）。仅发布 job 的封包步骤读取匹配的 PEM `SG_UPDATE_SIGNING_KEY`；
  不匹配或缺失则在远端写入前失败。原构件先验证并由 Windows CI 做安全扫描/冒烟；发布 job 保持二进制字节不变，
  在构建清单内嵌归属证明并增加两个签名库存文本文件，用无压缩 ZIP32 最终封装，再重做 ZIP/逐文件与构建身份校验。
- **保持旧协议。** Release 签名行 `<!-- shiguang-update-v2 BASE64 SIGNATURE -->` 签最终 ZIP 大小、SHA-256、
  架构、通道/版本、提交、源码序号和逐文件条目；包内 `UPDATE-INVENTORY.txt` 与 `UPDATE-INVENTORY.sig`
  用不同域 `shiguang-inventory/1` 签本构建身份及原始文件库存，不签自身，也不签 ZIP。
  两层身份和文件条目必须一致。P-256 ECDSA/SHA-256 的固定宽度 `r || s` 不是 Windows Authenticode。
- **独立归属证明。** 发布脚本先在 `shiguang-ownership/1` 域签名。签名输入依次是域、与旧库存相同的六行构建身份、
  除构建清单外的原始文件条目、空行和完整原始 JSON 字节。脚本把空行及之前的内容以标准 Base64 编码，
  与签名以点分隔，作为 `update_proof` 插入 JSON 首字段，再按原协议生成库存和 ZIP。
  新版在旧库存文件缺失时验证该签名，按原字节重建最终 JSON 和库存，校验任何在场的旧库存文件。
  旧客户端仍可通过原协议接收完整新包。更新和回滚不查询原 Release。
- 未签名构件和缺少所有可信证明的历史包需迁移至完整官方包。
  便携目录应只授予当前使用者可信写权限；不提权、不修改用户文件。包最多 64 MiB。
- 发布后仍需在真实 Windows x64 桌面从公开下载入口验证检查、暂存、重启、启动确认及回滚。客户端只用一页 30 个 Release 作为发现范围。返回不足 30 项即视为完整列表，直接按其中已验签的记录判定，不再额外请求：
列表里已找到的候选不会被补充查询的异常抹掉，也不浪费 API 限额。只有返回正好达到页大小（结果可能被截断）
且仍缺所需通道的有效签名时，才沿用原本适用的补充查询：无有效正式候选记录时另查 GitHub 的最新正式 Release，
测试通道无滚动记录时按固定 dev-latest 查询。列表请求、列表解析和此时真正需要的补充查询一样，出错即本次检查失败，
不会被当成“没有更新”。范围外的旧发布不会触发自动降级。

## Windows 包内容

| 文件 | 内容 |
| --- | --- |
| `shiguang.exe` | Windows x64 可执行文件，解压即用 |
| `shiguang-updater.exe` | 由主程序从独立目录启动的更新助手，不应手动运行 |
| `SHA256SUMS.txt` | EXE 与随包 DLL 的 SHA-256 |
| `UPDATE-INVENTORY.txt`、`UPDATE-INVENTORY.sig` | 最终分发包中的本构建身份与离线签名库存 |
| `BUILD-MANIFEST.json` | 最终分发包的独立签名归属证明、仓库、完整 ref 与 ref 对象、提交、事件、run 链接、Leaf 提交、Nim 与 gcc 版本、构建时间，以及每个文件的大小与 SHA-256 |

只有 exe 依赖非系统 DLL 时，包里才会多出对应 DLL，校验值同样记在清单里。判断包对应哪份源码只看清单的 `commit`；ZIP 自身的 SHA-256 写在发布说明里，也可从资产元数据查到。

## 校验已下载的包

Linux：从 [dev-latest](https://github.com/ToolDream/shiguang/releases/tag/dev-latest) 或[正式发布](https://github.com/ToolDream/shiguang/releases) 下载后按[Linux 安装指南](linux.md#下载与安装)先核对发布说明里的 SHA-256。运行仍需 GTK 4.14+ 和同时支持共享内存取屏与 Layer Shell 的 Wayland 合成器。

Windows ZIP：以下命令在解压后的目录内执行：

- Linux：`sha256sum -c SHA256SUMS.txt`
- macOS：`shasum -a 256 -c SHA256SUMS.txt`
- PowerShell：`Get-FileHash -Algorithm SHA256 .\shiguang.exe`，与 `SHA256SUMS.txt` 对照。

仓库脚本 `scripts/verify_dist.sh` 校验整包：ZIP 摘要、包内清单、每个文件的大小与 SHA-256、无清单外文件，并复核来源。

~~~sh
# 开发版：只认本次构建的提交
MODE=commit COMMIT=<完整提交> GH_REPO=<owner/repo> bash scripts/verify_dist.sh dist

# 正式版：连远端 ref 一起复核（需要 GH_TOKEN）
MODE=ref REF=refs/tags/v1.2.3 GH_REPO=<owner/repo> GH_TOKEN=<token> bash scripts/verify_dist.sh dist
~~~

## 发布脚本

`scripts/publish.sh dev|release` 由流水线调用。Windows 构件位于 `dist/`，Linux 构件单独位于 `dist/linux/`。需要 `GH_TOKEN`、`GH_REPO`、`RUN_URL`、`GITHUB_RUN_ID`、`LINUX_MANIFEST_SHA256` 和上述签名配置；`dev` 模式另需 `SHA`，`release` 模式另需完整 `REF`；可选 `DIST`（默认 `dist`）与 `ZIP_NAME`。发布 job 是唯一持有 `contents: write` 的环节，其余只有读权限，使用默认 `GITHUB_TOKEN`，不需要 PAT。

工作流仍由 push 或手动触发；只开 PR（包括 fork）不会触发本工作流，不能计为 PR 测试覆盖。
