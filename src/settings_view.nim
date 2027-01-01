import leaf
import leaf/native_theme
import std/[options, strutils, times, unicode]
import updater, update_policy, transfer_model
import leaf/ui as standard

const settingsTheme* = pinePaperTheme(ThemeMode.system)
  ## Shiguang's only appearance: Leaf's official Pine Paper preset. The window root
  ## switches the light/dark member from the live Windows setting on every turn.

proc mainKey(vk: uint32): string =
  case vk
  of 0x30..0x39, 0x41..0x5a: $char(vk)
  of 0x70..0x87: "F" & $(vk - 0x6f)
  of 0x20: "Space"
  of 0x21: "PgUp"
  of 0x22: "PgDn"
  of 0x23: "End"
  of 0x24: "Home"
  of 0x25: "←"
  of 0x26: "↑"
  of 0x27: "→"
  of 0x28: "↓"
  of 0x2d: "Ins"
  of 0x2e: "Del"
  else: "?"

proc chordNames(chord: uint32): seq[string] =
  for (bit, label) in [(2'u32, "Ctrl"), (1'u32, "Alt"), (4'u32, "Shift"), (8'u32, "Win")]:
    if ((chord shr 8) and bit) != 0: result.add(label)
  result.add(mainKey(chord and 255))

proc keycapWidth(name: string): int =
  case name.runeLen
  of 0..1: 26
  of 2: 32
  of 3: 36
  of 4: 40
  else: 48

proc caps(chord: uint32): seq[Node] =
  if chord == 0:
    return @[text("未注册", key = "unregistered", styles = style({"height": "20"}))]
  for i, name in chordNames(chord):
    if i > 0:
      result.add(text("+", key = "plus-" & $i, styles = style({"width": "10", "height": "20"})))
    # Keep standard.kbd semantics while sizing each keycap to match the mockup proportions.
    let keycap = standard.kbd(name, key = "cap-" & $i)
    result.add(ui(NodeKind.tag, key = keycap.key, text = name,
      styles = style({"width": $keycapWidth(name), "height": "26"}),
      attributes = keycap.attributes))

proc shortcutFeedback*(outcome: cint, active: uint32): string =
  let retained = if active == 0: "当前没有可用快捷键。"
    else: "仍使用 " & chordNames(active).join(" + ") & "。"
  case outcome
  of 0: ""
  of 1: "新组合键已被占用，" & retained
  of 2: "无法保存新组合键，" & retained
  of 3: "新组合键无效，" & retained
  else: "当前无法更改，" & retained

type
  SettingsTab* = enum
    stGeneral, stTransfer, stUpdate
  TransferActionKind* = enum
    taPowerOn, taPowerOff, taOpenDevices, taCloseDevices,
    taOpenDetails, taCloseDetails, taPauseDelivery, taResumeDelivery, taRetryDelivery,
    taAskCancelDelivery, taDismissCancelDelivery, taConfirmCancelDelivery,
    taExportInbox, taCopyPin, taAddDevice, taBackToDevices, taManualDevice,
    taSelectFound, taModeChange,
    taEditAddr, taEditPin, taEditKey, taToggleVerify,
    taGenerateKey, taCopyKey, taDerivePermit, taCopyPermit, taApprovePeer,
    taAskRevokePeer, taDismissRevokePeer, taConfirmRevokePeer
  TransferAction* = object
    kind*: TransferActionKind
    arg1*: string
    arg2*: string
    flag*: bool
  PairStep* = enum
    psDevices, psChoose, psDetails
  TransferUi* = object
    state*: TransferState
    showDevices*: bool
    detailKey*: string
    savedInbox*: seq[string]
    pendingCancelKey*: string
    pendingRevokePin*: string
    feedback*: string
    pairMode*: string
    pairStep*: PairStep
    pairAddr*: string
    pairPin*: string
    pairKey*: string
    pairPermit*: string
    pairVerified*: bool
    pairResetToken*: uint64
    onAction*: proc(action: TransferAction)
  UpdateAction* = enum
    uaStable, uaTest, uaAutoOff, uaAutoOn, uaDownload, uaRestart, uaCheck,
    uaCancelAutoInstall
  UpdateFeedback* = object
    action: UpdateAction
    message*: string
  UpdateUi* = object
    snapshot*: UpdateSnapshot
    feedback*: string
    channelOpen*: bool
    onChannelOpen*: Callback
    onAction*: proc(action: UpdateAction)

func updateActionFeedback*(action: UpdateAction, accepted: bool; busy = false): UpdateFeedback =
  # Accepted actions are described by the snapshot, not by a second success message.
  if accepted: return
  result.action = action
  result.message = case action
    of uaStable, uaTest, uaAutoOff, uaAutoOn: "无法保存更新设置，已保留原设置。"
    of uaDownload: "暂时无法开始下载，请稍后再试。"
    of uaCheck: "暂时无法检查更新，请稍后再试。"
    of uaCancelAutoInstall: "当前没有待取消的自动安装。"
    of uaRestart:
      if busy: "请先完成截图、编辑、保存或快捷键录入，再重启更新。"
      else: "暂时无法开始重启更新，请稍后再试。"

func nextUpdateFeedback*(current: UpdateFeedback; previous, snapshot: UpdateSnapshot;
                         replacement = none(UpdateFeedback)): UpdateFeedback =
  if replacement.isSome: return replacement.get
  if current.message.len == 0: return
  # Save errors survive unrelated checks; download/restart rejections apply only
  # to the candidate and phase the user tried to act on.
  let stale = case current.action
    of uaStable, uaTest: previous.settings.channel != snapshot.settings.channel
    of uaAutoOff, uaAutoOn: previous.settings.autoDownload != snapshot.settings.autoDownload
    of uaDownload, uaRestart, uaCheck, uaCancelAutoInstall:
      previous.phase != snapshot.phase or previous.candidate != snapshot.candidate or
        previous.settings.channel != snapshot.settings.channel or
        previous.autoInstall != snapshot.autoInstall
  if not stale: result = current

proc send(update: UpdateUi, action: UpdateAction) =
  if update.onAction != nil: update.onAction(action)

func channelLabel(channel: UpdateChannel): string =
  if channel == ucTest: "测试版" else: "正式版"

func buildLabel(build: UpdateBuild): string =
  if build.version.len == 0: "未知"
  else: build.version & " " & channelLabel(build.channel)

func checkFailureText*(failure: UpdateFailure): string =
  ## Localized guidance for a blocked check round. It reads only the structured
  ## reason: `UpdateSnapshot.error` stays a diagnostic and is never parsed here.
  case failure
  of ufNone: ""
  of ufInstalledInventory:
    "无法验证当前安装。请到 github.com/ToolDream/shiguang/releases 下载 Windows 完整包，解压到新目录运行。"
  of ufInstalledIo: "无法读取当前安装的更新文件，请检查目录权限和文件占用后重试。"
  of ufNetwork: "无法连接更新服务器或响应异常，请检查网络后重试。"
  of ufRemoteSignature: "符合条件的更新包未通过签名验证，本次没有安装任何更新。"
  of ufPersistence: "无法保存更新检查状态，本次检查没有开始。"
  of ufInternal: "更新检查未能完成，请稍后重试。"

proc lastCheckLabel(stamp: int64): string =
  # Persisted input need not be a date the local calendar can represent.
  if stamp <= 0: "尚未检查"
  elif stamp >= 253402214400'i64: "时间不可用"
  else: fromUnix(stamp).local.format("yyyy-MM-dd HH:mm")

const
  settingsTitle* = "拾光截图"
  settingsWidth* = 680
  settingsHeight* = 436
  settingsSidebarWidth* = 180
  settingsCaptionHeight* = 44

  settingsBodyInset* = 22
  settingsBodyWidth = settingsWidth - settingsSidebarWidth - 2 * settingsBodyInset

proc section(key: string, children: seq[Node], gap = "12"): Node =
  column(children, key = key, styles = style({"width": "full", "gap": gap}))

proc settingRow(key: string, children: seq[Node], height: int): Node =
  row(children, key = key, styles = style({"width": "full", "height": $height,
    "gap": "10", "justify": "between", "align": "center"}))

proc lineText(value, key: string, height = 20, grow = false): Node =
  text(value, key = key, styles = style({"width": "full", "height": $height,
    "flex_grow": $(if grow: 1 else: 0), "flex_shrink": $(if grow: 1 else: 0)}))

proc detailText(value, key: string, grow = false): Node =
  # GDI lays out the actual lines. Reserve a full-width glyph for each
  # non-ASCII rune and room to wrap at a word boundary.
  var units = 0
  for c in value.runes:
    units += (if not grow and int(c) < 128: 1 else: 2)
  let perLine = (settingsBodyWidth - (if grow: 60 else: 20)) div 7
  lineText(value, key, 20 * max(1, (units + perLine - 1) div perLine), grow)

proc settingsScroll(key: string, children: seq[Node], gap = "8"): Node =
  let content = standard.scrollAreaContent(children, key = key & "-content")
  let spaced = ui(NodeKind.column, key = content.key, children = children,
    attributes = content.attributes, styles = style({"width": "full", "gap": gap}))
  let viewport = standard.scrollArea(spaced, height = 1, key = key)
  ui(NodeKind.column, key = key, children = viewport.children, attributes = viewport.attributes,
    styles = style({"width": "full", "height": "1", "flex_grow": "1"}))

proc generalPage(chord: uint32, recording: bool, status: string, trayReady: bool,
                 toggleRecording: Callback, startup: cint, startupError: bool,
                 onStartup: Callback): seq[Node] =
  let entry = if recording:
    @[lineText("请按下新组合键  ·  Esc 取消", "recording", grow = true)]
  else: caps(chord)
  let changeLabel = if recording: "取消录入" elif status.len != 0: "重新录入" else: "更改"
  let startupStatus = case startup
    of 0: "未注册"
    of 1: "已注册，实际启动由 Windows 设置或策略决定"
    of 2: "已有其他路径的同名启动项，未改动"
    else: "无法读取启动项状态"
  let trayNote = if trayReady: "关闭设置窗口后，拾光仍在托盘待命。"
    else: "通知区域图标不可用，暂时无法关闭设置窗口。"
  var preferences = @[
    settingRow("shortcut", @[
      column(@[
        lineText("区域截图快捷键", "heading", 22),
        lineText("按下当前组合键，即可开始框选。", "description"),
        row(entry, key = "caps", styles = style({"width": "full", "height": "32",
          "gap": "4", "align": "center"}))
      ], key = "shortcut-labels", styles = style({"width": "full", "gap": "3",
        "flex_grow": "1", "flex_shrink": "1"})),
      leaf.button(changeLabel, onClick = toggleRecording, key = "change",
        styles = style({"width": (if changeLabel == "更改": "54" else: "78"), "height": "34"}))
    ], 80)
  ]
  if status.len > 0:
    preferences.add(detailText("ⓘ  " & status, "feedback"))
  preferences.add(@[
    standard.separator(key = "general-divider"),
    settingRow("startup-row", @[
      column(@[
        lineText("登录 Windows 时启动拾光", "startup-label", 22),
        lineText("开机自动驻留托盘，不弹出设置窗口。", "startup-description")
      ], key = "startup-labels", styles = style({"width": "full", "flex_grow": "1",
        "flex_shrink": "1", "gap": "2"})),
      leaf.switch("登录 Windows 时启动拾光", checked = startup == 1, key = "startup",
        disabled = startup > 1, onChange = onStartup,
        styles = style({"width": "44", "height": "28"}))
    ], 50)
  ])
  if startupError or startup > 1:
    preferences.add(detailText((if startupError: "无法更新启动项。当前：" else: "") &
      startupStatus, "startup-status"))
  @[
    lineText("常规", "general", 32),
    section("general-settings", preferences, "16"),
    lineText(trayNote, "general-tip", 26)
  ]

proc updatePage(update: UpdateUi): seq[Node] =
  let snapshot = update.snapshot
  let restarting = snapshot.phase == upRestarting
  # The transfer and its verification are one worker stage: never fake a finer split.
  let waiting = snapshot.phase == upReady and snapshot.installReady
  let (status, detail) = case snapshot.phase
    of upIdle:
      ((if snapshot.result == rrUpToDate: "已是最新版本" else: "手动更新"), "")
    of upChecking:
      ("正在检查更新",
       (if snapshot.autoInstall: "会接着下载并验证；取消只停止自动重启。" else: ""))
    of upCheckFailed: ("暂时无法检查更新", checkFailureText(snapshot.failure))
    of upAvailable:
      ("发现新版本",
       (if snapshot.autoInstall: "会自动下载并验证；取消只停止自动重启。" else: ""))
    of upDownloading:
      ("正在下载并验证",
       (if snapshot.autoInstall: "下载会继续；取消只停止自动重启。" else: ""))
    of upDownloadFailed:
      if snapshot.failure in {ufInstalledInventory, ufInstalledIo}:
        ("暂时无法安装更新", checkFailureText(snapshot.failure))
      else: ("下载未成功", "可以重试下载。")
    of upReady:
      if snapshot.failure in {ufInstalledInventory, ufInstalledIo}:
        ("暂时无法安装更新", "")
      else: ("新版本已就绪", (if waiting: "已下载，完成当前操作后自动安装。" else: "重启后生效"))
    of upRestarting: ("正在准备重启", "")
  # The round's own outcome stays visible next to a cached ready stage and is never
  # hidden by the old candidate; it comes first so a long identity cannot truncate it.
  let resultText = case snapshot.result
    of rrCheckFailed:
      let reason = checkFailureText(snapshot.failure)
      "ⓘ  " & (if reason.len != 0: reason else: "本次检查未能完成，没有安装任何更新。")
    of rrInstallFailed:
      if snapshot.failure in {ufInstalledInventory, ufInstalledIo}:
        "ⓘ  " & checkFailureText(snapshot.failure)
      else: "ⓘ  更新未能启动，已验证的安装包仍在，可稍后手动「重启更新」。"
    of rrUpToDate: (if snapshot.phase == upIdle: "" else: "本次检查没有可安装的新版本。")
    else: ""
  var infoParts: seq[string]
  if resultText.len > 0: infoParts.add(resultText)
  if detail.len > 0 and resultText.len == 0: infoParts.add(detail)
  if snapshot.candidate.isSome: infoParts.add(buildLabel(snapshot.candidate.get))
  let infoText = infoParts.join("  ·  ")
  var actions: seq[Node]
  if not restarting:
    if not snapshot.autoInstall:
      actions.add(leaf.button("检查并安装更新", key = "update-check",
        onClick = proc(e: Event) = update.send(uaCheck),
        styles = style({"width": "128", "height": "32"})))
    case snapshot.phase
    of upAvailable:
      if not snapshot.autoInstall:
        actions.add(leaf.button("下载更新", key = "update-action",
          onClick = proc(e: Event) = update.send(uaDownload),
          styles = style({"width": "96", "height": "32"})))
    of upDownloadFailed:
      actions.add(leaf.button("重试下载", key = "update-action",
        onClick = proc(e: Event) = update.send(uaDownload),
        styles = style({"width": "96", "height": "32"})))
    of upReady:
      if not snapshot.installReady:
        actions.add(leaf.button("重启更新", key = "update-action",
          onClick = proc(e: Event) = update.send(uaRestart),
          styles = style({"width": "96", "height": "32"})))
    else: discard
    if snapshot.autoInstall:
      actions.add(leaf.button("取消自动安装", key = "update-cancel",
        onClick = proc(e: Event) = update.send(uaCancelAutoInstall),
        styles = style({"width": "104", "height": "32"})))
  let idle = snapshot.phase == upIdle
  var state: seq[Node]
  let statusLine = lineText(status, "update-status", 22, grow = true)
  if actions.len <= 1:
    state.add(settingRow("update-state-status", @[statusLine] & actions, 36))
  else:
    state.add(statusLine)
    state.add(row(actions, key = "update-actions", styles = style({"width": "full",
      "height": "34", "gap": "8", "justify": "end", "align": "center"})))
  if snapshot.phase in {upIdle, upCheckFailed}:
    state.add(lineText("如有新版本，拾光将在空闲时自动重启。", "update-hint"))
  if snapshot.phase in {upChecking, upDownloading}:
    # The service reports the stage without a byte count.
    state.add(ui(NodeKind.spinner, key = "update-progress",
      styles = style({"width": "full", "height": "8"})))
  if infoText.len > 0 and not (idle and snapshot.candidate.isNone and resultText.len == 0):
    state.add(detailText(infoText, "update-candidate"))
  state.add(lineText("最近检查：" & lastCheckLabel(snapshot.settings.lastCheck), "last-check"))
  if update.feedback.len > 0:
    state.add(detailText("ⓘ  " & update.feedback, "update-feedback"))
  let switchStyle = style({"width": "44", "height": "28"})
  @[
    row(@[
      text("软件更新", key = "software-update", styles = style({"width": "102", "height": "32"})),
      text("当前版本 " & buildLabel(snapshot.installed), key = "installed-version",
        styles = style({"width": "full", "flex_grow": "1", "flex_shrink": "1", "height": "32"}))
    ], key = "update-header", styles = style({"width": "full", "height": "32", "gap": "10",
      "justify": "between", "align": "center"})),
    section("update-settings", @[
      row(@[
        text("更新通道", key = "channel-label", styles = style({"width": "full", "flex_grow": "1", "height": "22"})),
        standard.select(standard.selectTrigger(disabled = restarting, key = "update-channel-trigger"),
          standard.selectContent(@[standard.selectItem("stable", "正式版"),
            standard.selectItem("test", "测试版")]),
          value = (if snapshot.settings.channel == ucTest: "test" else: "stable"),
          open = update.channelOpen, key = "update-channel", label = "更新通道", width = 120,
          onOpenChange = update.onChannelOpen,
          onChange = proc(e: Event) =
            case e.value
            of "stable":
              if snapshot.settings.channel != ucStable: update.send(uaStable)
            of "test":
              if snapshot.settings.channel != ucTest: update.send(uaTest)
            else: discard)
      ], key = "channel-row", styles = style({"width": "full", "height": "48", "gap": "12",
        "justify": "between", "align": "center"})),
      standard.separator(key = "channel-divider"),
      row(@[
        column(@[
          text("自动下载更新", key = "auto-download-label",
            styles = style({"width": "full", "height": "20"})),
          text("每天检查一次，下载后由你决定何时重启。", key = "auto-download-description",
            styles = style({"width": "full", "height": "18"}))
        ], key = "auto-download-labels", styles = style({"width": "full", "flex_grow": "1", "gap": "2"})),
        leaf.switch("自动下载更新", checked = snapshot.settings.autoDownload, key = "auto-download",
          disabled = restarting, onChange = proc(e: Event) =
            update.send(if e.checked: uaAutoOn else: uaAutoOff), styles = switchStyle)
      ], key = "auto-download-row", styles = style({"width": "full", "height": "52", "gap": "12",
        "justify": "between", "align": "center"}))
    ], gap = "16"),
    standard.separator(key = "auto-download-divider"),
    section("update-state", state, gap = "4")
  ]

proc send(transfer: TransferUi, action: TransferAction) =
  if transfer.onAction != nil: transfer.onAction(action)

# Capture the payload now, not the loop variable's final value.
proc clicked(transfer: TransferUi, action: TransferAction): Callback =
  let handler = transfer.onAction
  result = proc(e: Event) =
    if handler != nil: handler(action)

proc sharingPower(transfer: TransferUi, key: string): Node =
  let s = transfer.state
  if s.stopPending:
    return leaf.button("重试保存关闭", key = key,
      onClick = transfer.clicked(TransferAction(kind: taPowerOff)),
      styles = style({"width": "104", "height": "32"}))
  leaf.switch("共享", checked = s.on, key = key, disabled = not s.loaded,
    onChange = proc(e: Event) =
      transfer.send(TransferAction(kind: (if e.checked: taPowerOn else: taPowerOff))),
    styles = style({"width": "66", "height": "32"}))

proc pinLines(pin: string): string =
  let grouped = pinGroups(pin)
  if isHex64(pin): grouped[0 ..< 35] & "\n" & grouped[36 .. ^1]
  else: grouped

proc pairingInput(value, key, placeholder: string, resetToken: uint64, onChange: Callback): Node =
  # A fill child on the horizontal axis keeps the EDIT's text width out of
  # the vertical scroll area's preferred width. The native EDIT scrolls its own text.
  row(@[standard.input(value, onChange = onChange, key = key,
    placeholder = placeholder, resetToken = resetToken)],
    key = key & "-row", styles = style({"width": "full", "height": "36"}))

proc transferDevicesPage(transfer: TransferUi): seq[Node] =
  let s = transfer.state
  let modeVal = if transfer.pairMode in ["lan", "direct", "relay"]: transfer.pairMode else: "lan"
  var scrollItems: seq[Node] = @[]

  let step = if s.on: transfer.pairStep else: psDevices
  for (message, key) in [(s.warning, "devices-warning"), (s.notice, "devices-notice")]:
    if message.len > 0: scrollItems.add(detailText("ⓘ  " & message, key))

  if step == psDevices:
    let localPinText = if s.pin.len > 0: pinLines(s.pin) else: "正在初始化本机指纹…"
    let localAddrText = if not s.loaded: "共享状态不可用"
      elif s.stopPending: "网络已停止 · 关闭尚未保存"
      elif not s.on: "共享未开启"
      elif s.addresses.len > 0: "本机地址：" & s.addresses.join(" / ")
      else: "当前无可用本机局域网地址"
    scrollItems.add(section("devices-local-card", @[
      row(@[
        text("本机设备指纹", key = "devices-local-heading",
          styles = style({"width": "full", "flex_grow": "1", "height": "20"})),
        leaf.button("复制指纹", key = "devices-copy-pin", disabled = not isHex64(s.pin),
          onClick = transfer.clicked(TransferAction(kind: taCopyPin)),
          styles = style({"width": "84", "height": "30"}))
      ], key = "devices-local-head", styles = style({"width": "full", "height": "30",
        "gap": "8", "justify": "between", "align": "center"})),
      lineText(localPinText, "devices-local-pin", 42),
      detailText(localAddrText, "devices-local-addr")
    ], gap = "6"))

    scrollItems.add(standard.separator(key = "devices-local-divider"))
    var peerNodes = @[
      settingRow("devices-peers-head", @[
        lineText("已批准设备（" & $s.peers.len & " 台）", "devices-peers-heading", grow = true),
        leaf.button("添加设备", key = "devices-add", disabled = not s.on or s.stopPending,
          onClick = transfer.clicked(TransferAction(kind: taAddDevice)),
          styles = style({"width": "102", "height": "34"}))
      ], 36),
      standard.separator(key = "devices-peers-divider")
    ]
    if s.peers.len == 0:
      peerNodes.add(lineText((if s.on: "尚未批准任何设备，不会发送文件。"
        else: "开启共享后，即可添加设备。"), "devices-peers-empty"))
    else:
      for idx, p in s.peers:
        let peerPin = p.pin
        let peerLabel = modeLabel(p.mode) & " · " &
          (if p.address.len > 0: p.address else: "等待对端连入") & " · " &
          (if p.keyed: "有密钥" else: "仅指纹")
        let peerStatus = if p.status.strip().len > 0: p.status.strip() else: "等待同步"
        let asking = transfer.pendingRevokePin == peerPin
        var peerRowBtns: seq[Node] = @[]
        if asking:
          peerRowBtns.add(leaf.button("确认撤销", key = "peer-confirm-revoke-" & $idx,
            onClick = transfer.clicked(TransferAction(kind: taConfirmRevokePeer, arg1: peerPin)),
            styles = style({"width": "78", "height": "28"})))
          peerRowBtns.add(leaf.button("暂不撤销", key = "peer-cancel-revoke-" & $idx,
            onClick = transfer.clicked(TransferAction(kind: taDismissRevokePeer)),
            styles = style({"width": "78", "height": "28"})))
        else:
          peerRowBtns.add(leaf.button("撤销", key = "peer-revoke-" & $idx,
            onClick = transfer.clicked(TransferAction(kind: taAskRevokePeer, arg1: peerPin)),
            styles = style({"width": "64", "height": "28"})))
        if idx > 0: peerNodes.add(standard.separator(key = "peer-rule-" & $idx))
        peerNodes.add(row(@[
          column(@[
            text(peerLabel, key = "peer-meta-" & $idx, styles = style({"width": "full", "height": "18"})),
            text(shortPin(peerPin) & " · " & peerStatus, key = "peer-status-" & $idx,
              styles = style({"width": "full", "height": "18"}))
          ], key = "peer-info-" & $idx, styles = style({"width": "full", "flex_grow": "1", "gap": "2"}))
        ] & peerRowBtns, key = "peer-row-" & $idx, styles = style({"width": "full", "height": "38",
          "gap": "6", "justify": "between", "align": "center"})))
        if asking:
          peerNodes.add(detailText("撤销后，此设备需要重新核对并批准才能传输。",
            "peer-revoke-note-" & $idx))
    scrollItems.add(section("devices-peers-card", peerNodes, gap = "8"))

  elif step == psChoose:
    scrollItems.add(settingRow("devices-choice", @[
      lineText("附近的设备（可选）", "devices-pair-heading", 22, grow = true),
      leaf.button("手工添加", key = "devices-manual",
        onClick = transfer.clicked(TransferAction(kind: taManualDevice)),
        styles = style({"width": "96", "height": "34"}))
    ], 34))
    if s.found.len == 0:
      scrollItems.add(lineText("暂未发现附近的局域网设备。", "devices-found-empty"))
    else:
      for idx, f in s.found:
        scrollItems.add(settingRow("found-row-" & $idx, @[
          lineText(f.address & " · " & shortPin(f.pin), "found-label-" & $idx, grow = true),
          leaf.button("填入", key = "found-fill-" & $idx,
            onClick = transfer.clicked(TransferAction(kind: taSelectFound, arg1: f.pin, arg2: f.address)),
            styles = style({"width": "64", "height": "30"}))
        ], 34))
  else:
    var pairNodes = @[lineText("连接方式", "pair-mode-label", 22)]
    var modes: seq[Node]
    for mode in ["lan", "direct", "relay"]:
      let selected = mode == modeVal
      modes.add(leaf.button((if selected: "✓  " else: "") & modeLabel(mode),
        key = "pair-mode-" & mode, disabled = selected,
        onClick = transfer.clicked(TransferAction(kind: taModeChange, arg1: mode)),
        styles = style({"width": "116", "height": "34"})))
    pairNodes.add(row(modes, key = "pair-mode-row", styles = style({"width": "full",
      "height": "34", "gap": "8"})))
    pairNodes.add(lineText("地址（IP:端口，公网被连方可留空）", "pair-addr-label"))
    pairNodes.add(pairingInput(transfer.pairAddr, "pair-addr", "对端或中继地址",
      transfer.pairResetToken,
      proc(e: Event) = transfer.send(TransferAction(kind: taEditAddr, arg1: e.value))))
    pairNodes.add(lineText("对方设备指纹", "pair-pin-label"))
    pairNodes.add(pairingInput(transfer.pairPin, "pair-pin", "对方 64 位小写十六进制指纹",
      transfer.pairResetToken,
      proc(e: Event) = transfer.send(TransferAction(kind: taEditPin, arg1: e.value))))
    pairNodes.add(lineText(pinLines(transfer.pairPin.strip()), "pair-pin-preview",
      if isHex64(transfer.pairPin.strip()): 42 else: 20))
    pairNodes.add(standard.checkbox("我已在对方设备上核对完整 64 位指纹",
      checked = transfer.pairVerified, key = "pair-verified",
      onChange = proc(e: Event) = transfer.send(TransferAction(kind: taToggleVerify, flag: e.checked))))

    pairNodes.add(row(@[
      leaf.button((if transfer.pairKey.len > 0: "更改共享密钥…" else: "填写共享密钥…"), key = "pair-edit-key",
        onClick = transfer.clicked(TransferAction(kind: taEditKey)),
        styles = style({"width": "136", "height": "36"})),
      leaf.button("复制密钥", key = "pair-copy-key", disabled = transfer.pairKey.len == 0,
        onClick = transfer.clicked(TransferAction(kind: taCopyKey)),
        styles = style({"width": "84", "height": "36"})),
      leaf.button("生成 256 位密钥", key = "pair-gen-key",
        onClick = transfer.clicked(TransferAction(kind: taGenerateKey)),
        styles = style({"width": "120", "height": "36"}))
    ], key = "pair-key-row", styles = style({"width": "full", "height": "36", "gap": "8", "align": "center"})))

    if modeVal == "relay":
      pairNodes.add(row(@[
        leaf.button("派生中继准入值", key = "pair-derive-permit",
          onClick = transfer.clicked(TransferAction(kind: taDerivePermit)),
          styles = style({"width": "124", "height": "32"})),
        leaf.button("复制准入值", key = "pair-copy-permit",
          onClick = transfer.clicked(TransferAction(kind: taCopyPermit)),
          disabled = transfer.pairPermit.len == 0,
          styles = style({"width": "96", "height": "32"}))
      ], key = "pair-relay-row", styles = style({"width": "full", "height": "32", "gap": "8", "align": "center"})))
      if transfer.pairPermit.len > 0:
        pairNodes.add(detailText("中继准入值：" & transfer.pairPermit, "pair-permit-value"))

    pairNodes.add(leaf.button("批准此设备", key = "pair-approve", disabled = not transfer.pairVerified,
      onClick = transfer.clicked(TransferAction(kind: taApprovePeer)),
      styles = style({"width": "116", "height": "34"})))

    scrollItems.add(section("devices-pair-card", pairNodes, gap = "8"))

  let backLabel = case step
    of psDevices: "‹ 传输记录"
    of psChoose: "‹ 我的设备"
    of psDetails: "‹ 上一步"
  let backAction = case step
    of psDevices: taCloseDevices
    of psChoose: taBackToDevices
    of psDetails: taAddDevice
  @[
    settingRow("devices-header", @[
      leaf.button(backLabel, key = "devices-back",
        onClick = transfer.clicked(TransferAction(kind: backAction)),
        styles = style({"width": (if step == psDevices: "88" else: "76"), "height": "34"})),
      lineText((if step == psDevices: "我的设备" else: "添加设备"), "devices-title", 32, grow = true)
    ] & (if step == psDevices: @[transfer.sharingPower("devices-power")] else: @[]), 34)
  ] & (if transfer.feedback.len > 0: @[detailText("ⓘ  " & transfer.feedback, "devices-feedback")] else: @[]) &
    @[settingsScroll("devices-scroll-" & $step, scrollItems)]

proc fileBadge(entry: FeedEntry): Node =
  let ext = entry.name.toLowerAscii().rsplit('.', 1)[^1]
  let label = case ext
    of "png", "jpg", "jpeg", "gif", "bmp", "webp", "heic", "heif":
      if not entry.isOutgoing and isHex64(entry.inbox.id): "收件图片:" & entry.inbox.id
      else: "IMG"
    of "zip", "7z", "rar", "tar", "gz", "xz", "bz2": "ZIP"
    of "pdf": "PDF"
    of "doc", "docx", "txt", "md", "rtf", "odt": "DOC"
    of "xlsx", "xls", "csv", "ods": "XLS"
    of "ppt", "pptx", "odp": "PPT"
    of "mp4", "mov", "mkv", "avi", "webm": "MOV"
    of "wav", "mp3", "m4a", "flac", "ogg": "AUD"
    else: "FILE"
  let badge = standard.badge(label, key = "file-icon-" & entry.key)
  ui(NodeKind.tag, key = badge.key, text = label, attributes = badge.attributes,
    styles = style({"width": "36", "height": "36"}))

proc feedCaption(name, device, status: string): string =
  # A single native button carries all three readable fields.
  name.replace("\t", " ").replace("\r", " ").replace("\n", " ") & "\t" &
    device.replace("\t", " ").replace("\r", " ").replace("\n", " ") & "\t" & status

proc transferDetail(transfer: TransferUi, feed: seq[FeedEntry], alerts: seq[Node]): seq[Node] =
  let s = transfer.state
  let sharing = s.loaded and s.on and not s.stopPending
  result = @[settingRow("transfer-detail-header", @[
    leaf.button("‹ 传输记录", key = "transfer-detail-back",
      onClick = transfer.clicked(TransferAction(kind: taCloseDetails)),
      styles = style({"width": "88", "height": "32"})),
    lineText("传输详情", "transfer-detail-title", 30, grow = true)
  ], 32)]
  var content = alerts
  for entry in feed:
    if entry.key != transfer.detailKey: continue
    let size = if entry.isOutgoing: entry.outgoing.total else: entry.inbox.size
    let stamp = if formatClock(entry.created).len > 0:
      fromUnix(entry.created).local.format("yyyy-MM-dd HH:mm") else: "时间未知"
    let fullName = detailText(entry.name, "transfer-detail-name", grow = true)
    # Wrapping is unconditional here, including an unbroken filename.
    content.add(section("transfer-detail-file", @[
      row(@[fileBadge(entry), fullName], key = "transfer-detail-file-head",
        styles = style({"width": "full", "gap": "10", "align": "center"})),
      lineText(stamp & "  ·  " & formatBytes(size), "transfer-detail-meta"),
      standard.separator(key = "transfer-detail-divider")
    ], gap = "6"))
    if not entry.isOutgoing:
      let item = entry.inbox
      let saved = item.id in transfer.savedInbox
      content.add(settingRow("transfer-receipt", @[
        lineText("来自 " & senderLabel(item, transfer.state.peers) &
          (if saved: "  ·  已保存" else: "  ·  已接收"), "transfer-receipt-sender", grow = true),
        leaf.button((if saved: "另存…" else: "保存…"), key = "transfer-detail-save",
          onClick = transfer.clicked(TransferAction(kind: taExportInbox, arg1: item.id)),
          styles = style({"width": "72", "height": "32"}))
      ], 36))
    else:
      content.add(lineText("发送去向", "dest-heading"))
      for target in entry.outgoing.rows:
        let rowKey = target.id & ":" & target.pin
        let confirming = target.cancelable and transfer.pendingCancelKey == target.id & "\0" & target.pin
        var actions: seq[Node]
        if confirming:
          actions.add(leaf.button("确认停止", key = "dest-confirm-" & rowKey,
            onClick = transfer.clicked(TransferAction(kind: taConfirmCancelDelivery, arg1: target.id, arg2: target.pin)),
            styles = style({"width": "76", "height": "30"})))
          actions.add(leaf.button("暂不停止", key = "dest-keep-" & rowKey,
            onClick = transfer.clicked(TransferAction(kind: taDismissCancelDelivery)),
            styles = style({"width": "76", "height": "30"})))
        elif target.cancelable:
          if sharing:
            if target.retryable:
              actions.add(leaf.button("重试", key = "dest-retry-" & rowKey,
                onClick = transfer.clicked(TransferAction(kind: taRetryDelivery, arg1: target.id, arg2: target.pin)),
                styles = style({"width": "58", "height": "30"})))
            if target.status != "unavailable":
              let paused = target.status == "paused"
              actions.add(leaf.button((if paused: "继续" else: "暂停"), key = "dest-pause-" & rowKey,
                onClick = transfer.clicked(TransferAction(kind: (if paused: taResumeDelivery else: taPauseDelivery),
                  arg1: target.id, arg2: target.pin)),
                styles = style({"width": "58", "height": "30"})))
          elif s.stopPending:
            actions.add(transfer.sharingPower("dest-power-" & rowKey))
          else:
            actions.add(leaf.button("开启共享", key = "dest-power-" & rowKey, disabled = not s.loaded,
              onClick = transfer.clicked(TransferAction(kind: taPowerOn)),
              styles = style({"width": "76", "height": "30"})))
          actions.add(leaf.button("停止", key = "dest-stop-" & rowKey,
            onClick = transfer.clicked(TransferAction(kind: taAskCancelDelivery, arg1: target.id, arg2: target.pin)),
            styles = style({"width": "58", "height": "30"})))
        let status = if not sharing and target.status in ["sending", "waiting"]: "共享未开启"
          elif not sharing and target.status == "confirming": "待对方确认"
          else: rowDetail(target)
        content.add(settingRow("dest-row-" & rowKey, @[
          column(@[
            lineText(target.device, "dest-device-" & rowKey),
            lineText(status, "dest-detail-" & rowKey)
          ], key = "dest-info-" & rowKey, styles = style({"width": "full", "flex_grow": "1",
            "flex_shrink": "1"}))
        ] & actions, 44))
        let pct = progressPercent(target.sent, target.total)
        if sharing and pct >= 0 and target.status in ["sending", "confirming", "paused"]:
          content.add(standard.progress(pct, key = "dest-prog-" & rowKey))
        if confirming:
          content.add(detailText("仅停止向「" & target.device & "」发送。对方已收到的文件会保留。",
            "dest-confirm-note-" & rowKey))
    result.add(settingsScroll("transfer-details-" & entry.key, content))
    return
  content.add(lineText("这条传输记录已过期。", "transfer-detail-missing"))
  result.add(settingsScroll("transfer-details-missing", content))

proc transferPage(transfer: TransferUi): seq[Node] =
  if transfer.showDevices: return transferDevicesPage(transfer)
  let s = transfer.state
  var alerts: seq[Node]
  for (message, key) in [(s.warning, "transfer-warning"), (s.notice, "transfer-notice"),
      (transfer.feedback, "transfer-feedback")]:
    if message.len > 0 and message != "已加入发送队列":
      alerts.add(detailText("ⓘ  " & message, key))

  let feed = buildFeed(s)
  if transfer.detailKey.len > 0: return transfer.transferDetail(feed, alerts)

  result = @[settingRow("transfer-header", @[
    lineText("传输记录", "transfer", 32, grow = true),
    transfer.sharingPower("transfer-power"),
    leaf.button("我的设备", key = "transfer-devices",
      onClick = transfer.clicked(TransferAction(kind: taOpenDevices)),
      styles = style({"width": "86", "height": "32"}))
  ], 32)]
  let canAdd = s.loaded and s.on and s.peers.len == 0 and not s.stopPending
  let addLink = standard.button("添加设备", key = "transfer-add", variant = standard.UiVariant.link)
  let addDevice = ui(NodeKind.button, key = addLink.key, text = addLink.text,
    attributes = addLink.attributes, onClick = transfer.clicked(TransferAction(kind: taAddDevice)),
    styles = style({"width": "55", "height": "26"}))
  let setup = row(@[
    addDevice,
    text("后，即可自动发送截图和文件。", key = "transfer-setup-hint",
      styles = style({"width": "168", "height": "23"}))
  ], key = "transfer-setup", styles = style({"width": "full", "height": "30",
    "justify": "center", "align": "center"}))
  if feed.len == 0:
    result.add(alerts)
    let copy = if canAdd: @[setup] else: @[
      lineText((if s.on and not s.stopPending: "截图或复制的文件"
        else: "开启共享后，截图或复制的文件"), "transfer-empty-desc", 23),
      lineText("会自动发送给已就绪的设备。", "transfer-empty-desc-next", 23)
    ]
    let empty = if s.loaded: @[
      lineText("设备互传", "transfer-illustration", 58),
      column(copy, key = "transfer-empty-copy", styles = style({"width": "full", "height": "46",
        "justify": "center", "align": "center"}))
    ] else: @[lineText("暂时无法读取传输记录", "transfer-empty-title", 24)]
    result.add(column(empty, key = "transfer-empty",
      styles = style({"width": "full", "height": "1", "flex_grow": "1",
        "gap": "12", "justify": "center", "align": "center"})))
    return

  var items = alerts
  if canAdd: items.add(setup)
  let today = now()
  var lastDay = ""
  for entry in feed:
    let day = transferDay(entry.created, today)
    if day != lastDay:
      lastDay = day
      items.add(settingRow("transfer-day-" & day, @[
        text(day, key = "transfer-date-" & day, styles = style({"width": (if day.len == 10: "74"
          elif day == "日期未知": "58" else: "36"),
          "height": "24"})),
        standard.separator(key = "transfer-divider-" & day)
      ], 25))
    let saved = not entry.isOutgoing and entry.inbox.id in transfer.savedInbox
    let quick = not entry.isOutgoing and not saved
    let dev = if not entry.isOutgoing: "↙  " & senderLabel(entry.inbox, s.peers)
      elif entry.outgoing.rows.len == 1: "↗  " & entry.outgoing.rows[0].device
      else: "↗  " & $entry.outgoing.rows.len & " 台设备"
    let status = if entry.isOutgoing: historyStatus(entry.outgoing, s.on)
      elif saved: "已保存" else: "已接收"
    let detail = leaf.button(feedCaption(entry.name, dev, status), key = "feed-open-" & entry.key,
      onClick = transfer.clicked(TransferAction(kind: taOpenDetails, arg1: entry.key)),
      styles = style({"width": "full", "flex_grow": "1", "flex_shrink": "1", "height": "54"}))
    var rowItems = @[fileBadge(entry), detail]
    if quick:
      rowItems.add(leaf.button("保存文件", key = "feed-save-" & entry.key,
        onClick = transfer.clicked(TransferAction(kind: taExportInbox, arg1: entry.inbox.id)),
        styles = style({"width": "30", "height": "40"})))
    items.add(row(rowItems, key = "feed-row-" & entry.key,
      styles = style({"width": "full", "height": "54", "gap": "10", "align": "center"})))
  result.add(settingsScroll("transfer-scroll", items, gap = "0"))

proc settingsView*(chord: uint32, recording: bool, status: string, trayReady: bool,
                   toggleRecording, quit: Callback, minimize: Callback = nil,
                   close: Callback = nil, startup: cint = 0, startupError = false,
                   onStartup: Callback = nil,
                   update = UpdateUi(snapshot: UpdateSnapshot(settings: defaultUpdateSettings())),
                   transfer = TransferUi(),
                   activeTab: SettingsTab = stGeneral,
                   onSelectTab: proc(tab: SettingsTab) = nil): Node =
  let trayLabel = if trayReady: "●  托盘运行中"
    else: "●  通知区域图标不可用"
  let hasNewUpdate = update.snapshot.phase in {upAvailable, upReady}
  let updateNavLabel = if hasNewUpdate: "软件更新  ·  新版本" else: "软件更新"
  let navButtonStyle = style({"width": "full", "height": "36"})
  let captionButton = style({"width": "44", "height": $settingsCaptionHeight})
  let selectGeneral: Callback = proc(e: Event) =
    if onSelectTab != nil: onSelectTab(stGeneral)
  let selectTransfer: Callback = proc(e: Event) =
    if onSelectTab != nil: onSelectTab(stTransfer)
  let selectUpdate: Callback = proc(e: Event) =
    if onSelectTab != nil: onSelectTab(stUpdate)
  let captionRow = row(@[
    text(settingsTitle, key = "caption", styles = style({"width": "full",
      "height": $settingsCaptionHeight, "flex_grow": "1"})),
    leaf.button("最小化", key = "minimize", onClick = minimize, styles = captionButton),
    leaf.button("关闭", key = "close", onClick = close, styles = captionButton)
  ], key = "caption-row", styles = style({"width": "full", "height": $settingsCaptionHeight,
    "align": "center"}))
  let sidebar = column(@[
    column(@[
      leaf.button("常规", key = "nav-general", onClick = selectGeneral, styles = navButtonStyle),
      leaf.button("传输", key = "nav-transfer", onClick = selectTransfer, styles = navButtonStyle),
      leaf.button(updateNavLabel, key = "nav-update", onClick = selectUpdate, styles = navButtonStyle)
    ], key = "sidebar-nav", styles = style({"width": "full", "gap": "4"})),
    column(@[], key = "sidebar-spacer", styles = style({"width": "full", "height": "full", "flex_grow": "1"})),
    lineText(trayLabel, "tray", 26),
    leaf.button("退出拾光", key = "quit", onClick = quit,
      styles = style({"width": "full", "height": "34"}))
  ], key = "sidebar", styles = style({"width": $settingsSidebarWidth, "height": "full",
    "padding": "14", "gap": "2"}))
  let bodyChildren = case activeTab
    of stGeneral:
      generalPage(chord, recording, status, trayReady, toggleRecording, startup, startupError, onStartup)
    of stTransfer:
      transferPage(transfer)
    of stUpdate:
      updatePage(update)
  let pageGap = case activeTab
    of stGeneral: "24"
    of stTransfer: "4"
    of stUpdate: "16"
  let body = column(bodyChildren, key = "body", styles = style({"width": "full",
    "height": "full", "flex_grow": "1", "px": $settingsBodyInset, "py": "14", "gap": pageGap}))
  column(@[
    captionRow,
    row(@[sidebar, body], key = "workspace", styles = style({"width": "full",
      "height": "full", "flex_grow": "1"}))
  ], key = "settings", styles = style({"width": "full", "height": "full"}))

type
  SettingsStyleSync* = object
    styledRevision*: uint64
    hasStyled*: bool
  SelectPopupColors* = object
    surface*, active*, border*, ink*, activeInk*, muted*: uint32
  SelectPopupRemap* = object
    rowHighlighted*: bool

proc syncSettingsStyle*(sync: var SettingsStyleSync, revision: uint64,
                        applyStyle: proc() {.raises: [].}; force = false) {.raises: [].} =
  if force or not sync.hasStyled or sync.styledRevision != revision:
    sync.styledRevision = revision
    sync.hasStyled = true
    applyStyle()

proc runSettingsSafeTick*(sync: var SettingsStyleSync, runTurn: proc(),
                          currentRevision: proc(): uint64,
                          applyStyle: proc() {.raises: [].}) =
  ## Leaf drains button clicks, tab switches, and select updates inside safeListTurn
  ## (outside dispatchMessage/dialogMessage). Re-apply Win32 styling whenever that
  ## turn commits a new revision or before the first styling pass.
  let before = currentRevision()
  runTurn()
  let after = currentRevision()
  sync.syncSettingsStyle(after, applyStyle, force = after != before)

func remapSelectBrush*(state: var SelectPopupRemap, color: uint32,
                       leafLight, leafDark: NativePalette,
                       target: SelectPopupColors): uint32 =
  if color == colorRef(leafLight.accentSoft) or color == colorRef(leafDark.accentSoft):
    state.rowHighlighted = true
    target.active
  elif color == colorRef(leafLight.line) or color == colorRef(leafDark.line):
    state.rowHighlighted = false
    target.border
  else:
    state.rowHighlighted = false
    target.surface

func remapSelectInk*(state: SelectPopupRemap, color: uint32,
                     leafLight, leafDark: NativePalette,
                     target: SelectPopupColors): uint32 =
  if state.rowHighlighted:
    target.activeInk
  elif color == colorRef(leafLight.muted) or color == colorRef(leafDark.muted):
    target.muted
  else:
    target.ink
