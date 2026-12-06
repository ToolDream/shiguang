import leaf
import leaf/native_theme
import std/[options, strutils, times]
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
  case name.len
  of 0..1: 32
  of 2: 36
  of 3: 42
  of 4: 48
  else: 56

proc caps(chord: uint32): seq[Node] =
  if chord == 0:
    return @[text("未注册", key = "unregistered", styles = style({"height": "20"}))]
  for i, name in chordNames(chord):
    if i > 0:
      result.add(text("+", key = "plus-" & $i, styles = style({"width": "10", "height": "20"})))
    # Keep standard.kbd semantics while sizing each keycap to match the mockup proportions.
    let keycap = standard.kbd(name, key = "cap-" & $i)
    result.add(ui(NodeKind.tag, key = keycap.key, text = name,
      styles = style({"width": $keycapWidth(name), "height": "32"}),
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
    taToggleDestinations, taAskCancelDelivery, taDismissCancelDelivery, taConfirmCancelDelivery,
    taExportInbox, taCopyPin, taSelectFound, taModeOpen, taModeChange,
    taEditAddr, taEditPin, taEditKey, taToggleVerify,
    taGenerateKey, taCopyKey, taDerivePermit, taCopyPermit, taApprovePeer,
    taAskRevokePeer, taDismissRevokePeer, taConfirmRevokePeer
  TransferAction* = object
    kind*: TransferActionKind
    arg1*: string
    arg2*: string
    flag*: bool
  TransferUi* = object
    state*: TransferState
    showDevices*: bool
    expandedFileId*: string
    pendingCancelKey*: string
    pendingRevokePin*: string
    feedback*: string
    pairMode*: string
    pairModeOpen*: bool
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
    "当前安装缺少或无法验证更新签名，请退出并完整解压官方便携包。"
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
  settingsTitle* = "拾光截图 · 设置"
  settingsWidth* = 680
  settingsHeight* = 436
  settingsSidebarWidth* = 180
  settingsCaptionHeight* = 44

proc settingsCard(key: string, children: seq[Node], gap = "12"): Node =
  ui(NodeKind.column, key = key, children = children, attributes = standard.card(@[]).attributes,
    styles = style({"width": "full", "padding": "16", "gap": gap}))

proc generalPage(chord: uint32, recording: bool, status: string, trayReady: bool,
                 toggleRecording: Callback, startup: cint, startupError: bool,
                 onStartup: Callback): seq[Node] =
  let entry = if recording:
    @[text("请按下新组合键  ·  Esc 取消", key = "recording", styles = style({"height": "22"}))]
  else: caps(chord)
  let changeLabel = if recording: "取消录入" elif status.len != 0: "重新录入" else: "更改"
  let startupStatus = case startup
    of 0: "未注册"
    of 1: "已注册，实际启动由 Windows 设置或策略决定"
    of 2: "已有其他路径的同名启动项，未改动"
    else: "无法读取启动项状态"
  let startupFeedback =
    if startupError or startup > 1:
      @[text((if startupError: "无法更新启动项。当前：" else: "") & startupStatus,
        key = "startup-status", styles = style({"width": "full", "height": "24"}))]
    else: @[]
  let shortcutFeedback =
    if status.len > 0: @[text("ⓘ  " & status, key = "feedback",
      styles = style({"width": "full", "height": "24"}))]
    else: @[]
  let generalCard = settingsCard("general-settings", @[
    column(@[
      text("区域截图快捷键", key = "heading", styles = style({"width": "full", "height": "20"})),
      text("按下当前组合键，即可开始框选。", key = "description",
        styles = style({"width": "full", "height": "18"}))
    ], key = "shortcut-labels", styles = style({"width": "full", "gap": "2"})),
    row(@[
      row(entry, key = "caps", styles = style({"width": "full", "flex_grow": "1",
        "gap": "4", "align": "center"})),
      leaf.button(changeLabel, onClick = toggleRecording, key = "change",
        styles = style({"width": "88", "height": "34"}))
    ], key = "shortcut", styles = style({"width": "full", "height": "34", "gap": "10",
      "justify": "between", "align": "center"}))
  ] & shortcutFeedback & @[
    standard.separator(key = "general-divider"),
    row(@[
      column(@[
        text("登录 Windows 时启动拾光", key = "startup-label",
          styles = style({"width": "full", "height": "20"})),
        text("开机自动驻留托盘，不弹出设置窗口。", key = "startup-description",
          styles = style({"width": "full", "height": "18"}))
      ], key = "startup-labels", styles = style({"width": "full", "flex_grow": "1", "gap": "2"})),
      leaf.switch("登录 Windows 时启动拾光", checked = startup == 1, key = "startup",
        disabled = startup > 1, onChange = onStartup,
        styles = style({"width": "44", "height": "28"}))
    ], key = "startup-row", styles = style({"width": "full", "height": "40", "gap": "12",
      "justify": "between", "align": "center"}))
  ] & startupFeedback, gap = "10")
  let trayNote = if trayReady: "关闭设置窗口后，拾光仍在托盘待命。"
    else: "通知区域图标不可用，暂时无法关闭设置窗口。"
  @[
    column(@[
      text("常规", key = "general", styles = style({"width": "full", "height": "28"})),
      text("管理截图快捷键与 Windows 登录启动设置。", key = "general-subtitle",
        styles = style({"width": "full", "height": "18"}))
    ], key = "general-header", styles = style({"width": "full", "gap": "2"})),
    generalCard,
    column(@[], key = "general-spacer", styles = style({"width": "full", "height": "full", "flex_grow": "1"})),
    text(trayNote, key = "general-tip",
      styles = style({"width": "full", "height": "24"}))
  ]

proc updatePage(update: UpdateUi): seq[Node] =
  let snapshot = update.snapshot
  let restarting = snapshot.phase == upRestarting
  # The transfer and its verification are one worker stage: never fake a finer split.
  let waiting = snapshot.phase == upReady and snapshot.installReady
  let (status, detail) = case snapshot.phase
    of upIdle:
      ((if snapshot.settings.lastCheck == 0: "等待自动检查" else: "已是最新版本"),
       (if snapshot.settings.lastCheck == 0: "每天自动检查一次更新通道。" else: ""))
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
    of upDownloadFailed: ("下载未成功", "可以重试下载。")
    of upReady:
      ("新版本已就绪", (if waiting: "已下载，完成当前操作后自动安装。" else: "重启后生效"))
    of upRestarting: ("正在准备重启", "")
  # The round's own outcome stays visible next to a cached ready stage and is never
  # hidden by the old candidate; it comes first so a long identity cannot truncate it.
  let resultText = case snapshot.result
    of rrCheckFailed:
      let reason = checkFailureText(snapshot.failure)
      "ⓘ  " & (if reason.len != 0: reason else: "本次检查未能完成，没有安装任何更新。")
    of rrInstallFailed: "ⓘ  更新未能启动，已验证的安装包仍在，可稍后手动「重启更新」。"
    of rrUpToDate: (if snapshot.phase == upIdle: "" else: "本次检查没有可安装的新版本。")
    else: ""
  var infoParts: seq[string]
  if resultText.len > 0: infoParts.add(resultText)
  if detail.len > 0 and resultText.len == 0: infoParts.add(detail)
  if snapshot.candidate.isSome: infoParts.add(buildLabel(snapshot.candidate.get))
  let infoText = infoParts.join("  ·  ")
  var statusRow = @[text(status, key = "update-status",
    styles = style({"width": "full", "flex_grow": "1", "height": "22"}))]
  if snapshot.phase in {upChecking, upDownloading}:
    # The service reports only check/transfer phase, not downloaded bytes.
    statusRow.add(ui(NodeKind.spinner, key = "update-progress",
      styles = style({"width": "104", "height": "10"})))
  var state: seq[Node] = @[row(statusRow, key = "update-state-status",
    styles = style({"width": "full", "height": "22", "gap": "12", "justify": "between",
      "align": "center"}))]
  if infoText.len > 0:
    state.add(text(infoText, key = "update-candidate",
      styles = style({"width": "full", "height": "18"})))
  var actions: seq[Node]
  if not restarting:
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
  if actions.len > 0:
    # The hint stays beside the buttons, so a long candidate or result line never
    # competes with them for width.
    var actionRow = @[text("找到新版本后空闲自动重启", key = "update-hint",
      styles = style({"width": "full", "flex_grow": "1", "height": "18"}))]
    actionRow.add(actions)
    state.add(row(actionRow, key = "update-actions", styles = style({"width": "full",
      "height": "32", "gap": "8", "justify": "start", "align": "center"})))
  let switchStyle = style({"width": "44", "height": "28"})
  @[
    row(@[
      text("软件更新", key = "software-update", styles = style({"width": "108", "height": "28"})),
      text("当前版本 " & buildLabel(snapshot.installed), key = "installed-version",
        styles = style({"width": "full", "flex_grow": "1", "height": "20"}))
    ], key = "update-header", styles = style({"width": "full", "height": "28", "gap": "12",
      "justify": "between", "align": "center"})),
    settingsCard("update-settings", @[
      row(@[
        text("更新通道", key = "channel-label", styles = style({"width": "full", "flex_grow": "1", "height": "22"})),
        standard.select(standard.selectTrigger(disabled = restarting, key = "update-channel-trigger"),
          standard.selectContent(@[standard.selectItem("stable", "正式版"),
            standard.selectItem("test", "测试版")]),
          value = (if snapshot.settings.channel == ucTest: "test" else: "stable"),
          open = update.channelOpen, key = "update-channel", label = "更新通道", width = 148,
          onOpenChange = update.onChannelOpen,
          onChange = proc(e: Event) =
            case e.value
            of "stable":
              if snapshot.settings.channel != ucStable: update.send(uaStable)
            of "test":
              if snapshot.settings.channel != ucTest: update.send(uaTest)
            else: discard)
      ], key = "channel-row", styles = style({"width": "full", "height": "36", "gap": "12",
        "justify": "between", "align": "center"})),
      standard.separator(key = "channel-divider"),
      row(@[
        column(@[
          text("自动下载更新", key = "auto-download-label",
            styles = style({"width": "full", "height": "20"})),
          text("每天检查一次，后台下载完成后由你决定何时重启", key = "auto-download-description",
            styles = style({"width": "full", "height": "18"}))
        ], key = "auto-download-labels", styles = style({"width": "full", "flex_grow": "1", "gap": "2"})),
        leaf.switch("自动下载更新", checked = snapshot.settings.autoDownload, key = "auto-download",
          disabled = restarting, onChange = proc(e: Event) =
            update.send(if e.checked: uaAutoOn else: uaAutoOff), styles = switchStyle)
      ], key = "auto-download-row", styles = style({"width": "full", "height": "36", "gap": "12",
        "justify": "between", "align": "center"}))
    ], gap = "12"),
    settingsCard("update-state-card", state, gap = "4"),
    text("最近检查：" & lastCheckLabel(snapshot.settings.lastCheck), key = "last-check",
      styles = style({"width": "full", "height": "18"}))
  ] & (if update.feedback.len == 0: @[] else: @[
    text("ⓘ  " & update.feedback, key = "update-feedback",
      styles = style({"width": "full", "height": "20"}))])

proc send(transfer: TransferUi, action: TransferAction) =
  if transfer.onAction != nil: transfer.onAction(action)

# Capture the payload now, not the loop variable's final value.
proc clicked(transfer: TransferUi, action: TransferAction): Callback =
  let handler = transfer.onAction
  result = proc(e: Event) =
    if handler != nil: handler(action)

proc transferDevicesPage(transfer: TransferUi): seq[Node] =
  let s = transfer.state
  let modeVal = if transfer.pairMode in ["lan", "direct", "relay"]: transfer.pairMode else: "lan"
  let powerLabel = if s.stopPending: "重试保存关闭" elif s.on: "关闭共享" else: "开启共享"
  let powerAction = if s.on or s.stopPending: taPowerOff else: taPowerOn
  var scrollItems: seq[Node] = @[]

  if transfer.feedback.len > 0:
    scrollItems.add(text("ⓘ  " & transfer.feedback, key = "devices-feedback",
      styles = style({"width": "full", "height": "20"})))

  let localPinText = if s.pin.len > 0: pinGroups(s.pin) else: "正在初始化本机指纹…"
  let localAddrText = if s.addresses.len > 0: "本机地址：" & s.addresses.join(" / ")
    else: "当前无可用本机局域网地址"
  scrollItems.add(settingsCard("devices-local-card", @[
    row(@[
      text("本机设备指纹", key = "devices-local-heading",
        styles = style({"width": "full", "flex_grow": "1", "height": "20"})),
      leaf.button("复制指纹", key = "devices-copy-pin",
        onClick = transfer.clicked(TransferAction(kind: taCopyPin)),
        styles = style({"width": "84", "height": "30"}))
    ], key = "devices-local-head", styles = style({"width": "full", "height": "30",
      "gap": "8", "justify": "between", "align": "center"})),
    text(localPinText, key = "devices-local-pin", styles = style({"width": "full", "height": "20"})),
    text(localAddrText, key = "devices-local-addr", styles = style({"width": "full", "height": "18"}))
  ], gap = "6"))

  var peerNodes: seq[Node] = @[
    text("已批准设备（" & $s.peers.len & " 台）", key = "devices-peers-heading",
      styles = style({"width": "full", "height": "20"}))
  ]
  if s.peers.len == 0:
    peerNodes.add(text("尚未批准任何设备，不会发送文件。", key = "devices-peers-empty",
      styles = style({"width": "full", "height": "18"})))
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
      peerNodes.add(row(@[
        column(@[
          text(peerLabel, key = "peer-meta-" & $idx, styles = style({"width": "full", "height": "18"})),
          text(shortPin(peerPin) & " · " & peerStatus, key = "peer-status-" & $idx,
            styles = style({"width": "full", "height": "18"}))
        ], key = "peer-info-" & $idx, styles = style({"width": "full", "flex_grow": "1", "gap": "2"}))
      ] & peerRowBtns, key = "peer-row-" & $idx, styles = style({"width": "full", "height": "38",
        "gap": "6", "justify": "between", "align": "center"})))
  scrollItems.add(settingsCard("devices-peers-card", peerNodes, gap = "8"))

  if s.on:
    var pairNodes: seq[Node] = @[
      text("添加或更新设备", key = "devices-pair-heading",
        styles = style({"width": "full", "height": "20"}))
    ]
    if s.found.len == 0:
      pairNodes.add(text("附近局域网设备：暂未发现", key = "devices-found-empty",
        styles = style({"width": "full", "height": "18"})))
    else:
      for idx, f in s.found:
        let fPin = f.pin
        let fAddr = f.address
        pairNodes.add(row(@[
          text(fAddr & " · " & shortPin(fPin), key = "found-label-" & $idx,
            styles = style({"width": "full", "flex_grow": "1", "height": "20"})),
          leaf.button("填入", key = "found-fill-" & $idx,
            onClick = transfer.clicked(TransferAction(kind: taSelectFound, arg1: fPin, arg2: fAddr)),
            styles = style({"width": "64", "height": "28"}))
        ], key = "found-row-" & $idx, styles = style({"width": "full", "height": "28",
          "gap": "8", "justify": "between", "align": "center"})))

    pairNodes.add(row(@[
      text("连接方式", key = "pair-mode-label", styles = style({"width": "full", "flex_grow": "1", "height": "22"})),
      standard.select(standard.selectTrigger(key = "pair-mode-trigger"),
        standard.selectContent(@[
          standard.selectItem("lan", "同一局域网"),
          standard.selectItem("direct", "公网直连"),
          standard.selectItem("relay", "自建中继")
        ]),
        value = modeVal, open = transfer.pairModeOpen, key = "pair-mode",
        label = "连接方式", width = 148,
        onOpenChange = proc(e: Event) = transfer.send(TransferAction(kind: taModeOpen, flag: e.open)),
        onChange = proc(e: Event) = transfer.send(TransferAction(kind: taModeChange, arg1: e.value)))
    ], key = "pair-mode-row", styles = style({"width": "full", "height": "36", "gap": "12",
      "justify": "between", "align": "center"})))

    pairNodes.add(standard.input(transfer.pairAddr,
      onChange = proc(e: Event) = transfer.send(TransferAction(kind: taEditAddr, arg1: e.value)),
      key = "pair-addr", placeholder = "对端或中继地址（IP:端口，公网被连方可留空）",
      resetToken = transfer.pairResetToken))
    pairNodes.add(standard.input(transfer.pairPin,
      onChange = proc(e: Event) = transfer.send(TransferAction(kind: taEditPin, arg1: e.value)),
      key = "pair-pin", placeholder = "对方 64 位小写十六进制指纹",
      resetToken = transfer.pairResetToken))
    pairNodes.add(text(pinGroups(transfer.pairPin.strip()), key = "pair-pin-preview",
      styles = style({"width": "full", "height": "20"})))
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
        pairNodes.add(text("中继准入值：" & transfer.pairPermit, key = "pair-permit-value",
          styles = style({"width": "full", "height": "20"})))

    pairNodes.add(leaf.button("批准此设备", key = "pair-approve",
      onClick = transfer.clicked(TransferAction(kind: taApprovePeer)),
      styles = style({"width": "116", "height": "34"})))

    scrollItems.add(settingsCard("devices-pair-card", pairNodes, gap = "8"))

  @[
    row(@[
      leaf.button("‹ 传输", key = "devices-back",
        onClick = transfer.clicked(TransferAction(kind: taCloseDevices)),
        styles = style({"width": "72", "height": "30"})),
      text("我的设备", key = "devices-title",
        styles = style({"width": "full", "flex_grow": "1", "height": "28"})),
      leaf.button(powerLabel, key = "devices-power",
        onClick = transfer.clicked(TransferAction(kind: powerAction)),
        styles = style({"width": "92", "height": "32"}))
    ], key = "devices-header", styles = style({"width": "full", "height": "32", "gap": "10",
      "justify": "between", "align": "center"})),
    standard.scrollArea(
      standard.scrollAreaContent(scrollItems, key = "devices-scroll-content"),
      height = 290.0, key = "devices-scroll")
  ]

proc fileBadge(entry: FeedEntry): Node =
  let ext = entry.name.toLowerAscii().rsplit('.', 1)[^1]
  let label = case ext
    of "png", "jpg", "jpeg", "gif", "bmp", "webp", "heic", "heif":
      if not entry.isOutgoing and isHex64(entry.inbox.id): "收件图片:" & entry.inbox.id
      else: "图片"
    of "mp4", "mov", "mkv", "avi", "webm": "视频"
    of "pdf", "doc", "docx", "txt", "md", "xlsx": "文档"
    else: "文件"
  let badge = standard.badge(label, key = "file-icon-" & entry.key)
  ui(NodeKind.tag, key = badge.key, text = label, attributes = badge.attributes,
    styles = style({"width": "44", "height": "36"}))

proc transferPage(transfer: TransferUi): seq[Node] =
  if transfer.showDevices:
    return transferDevicesPage(transfer)
  let s = transfer.state
  let fact = connectionFact(s)
  var statusChildren: seq[Node] = @[
    text("●  " & fact, key = "transfer-status",
      styles = style({"width": "full", "flex_grow": "1", "height": "24"}))
  ]
  if s.loaded and not s.on:
    statusChildren.add(leaf.button((if s.stopPending: "重试保存关闭" else: "开启共享"), key = "transfer-quick-on",
      onClick = transfer.clicked(TransferAction(kind: (if s.stopPending: taPowerOff else: taPowerOn))),
      styles = style({"width": "88", "height": "30"})))

  var scrollItems: seq[Node] = @[]
  var banners: seq[string] = @[]
  if s.warning.len > 0: banners.add(s.warning)
  if s.notice.len > 0: banners.add(s.notice)
  if transfer.feedback.len > 0: banners.add(transfer.feedback)
  if banners.len > 0:
    scrollItems.add(text("ⓘ  " & banners.join(" · "), key = "transfer-notice",
      styles = style({"width": "full", "height": "20"})))

  let feed = buildFeed(s)
  if feed.len == 0:
    let emptyTitle = if not s.loaded: "暂时无法读取传输记录" elif not s.on: "共享未开启" else: "暂无近期传输"
    let emptyDesc =
      if not s.on: "开启共享并完成双端配对后，截图或复制的文件会自动投递给已就绪设备。"
      elif s.peers.len == 0: "请点右上角“我的设备”完成双端配对。"
      else: "完成截图复制/另存或在资源管理器复制普通文件后，会在此按文件显示收发状态。"
    scrollItems.add(settingsCard("transfer-empty", @[
      text(emptyTitle, key = "transfer-empty-title", styles = style({"width": "full", "height": "22"})),
      text(emptyDesc, key = "transfer-empty-desc", styles = style({"width": "full", "height": "20"}))
    ], gap = "6"))
  else:
    let today = now().format("yyyy-MM-dd")
    var lastDate = ""
    for idx, entry in feed:
      if entry.created > 0 and entry.created < 253402214400'i64:
        let day = fromUnix(entry.created).local.format("yyyy-MM-dd")
        if day != lastDate:
          lastDate = day
          scrollItems.add(text((if day == today: "今天" else: day), key = "transfer-date-" & day,
            styles = style({"width": "full", "height": "20"})))
      if not entry.isOutgoing:
        let item = entry.inbox
        let itemId = item.id
        scrollItems.add(settingsCard("feed-in-" & $idx, @[
          row(@[
            fileBadge(entry),
            column(@[
              leaf.button(item.name, key = "feed-in-name-" & $idx,
                onClick = transfer.clicked(TransferAction(kind: taExportInbox, arg1: itemId)), styles = style({"width": "full", "height": "20"})),
              text(inboxSubtitle(item), key = "feed-in-sub-" & $idx, styles = style({"width": "full", "height": "18"}))
            ], key = "feed-in-info-" & $idx, styles = style({"width": "full", "flex_grow": "1", "gap": "2"})),
            leaf.button("保存…", key = "feed-in-export-" & $idx,
              onClick = transfer.clicked(TransferAction(kind: taExportInbox, arg1: itemId)),
              styles = style({"width": "72", "height": "30"}))
          ], key = "feed-in-row-" & $idx, styles = style({"width": "full", "height": "40",
            "gap": "10", "justify": "between", "align": "center"}))
        ], gap = "6"))
      else:
        let group = entry.outgoing
        let fileId = group.fileId
        let expanded = transfer.expandedFileId == fileId
        let active = activeProgressRow(group)
        var cardChildren: seq[Node] = @[
          row(@[
            fileBadge(entry),
            column(@[
              leaf.button(group.name, key = "feed-out-name-" & $idx,
                onClick = transfer.clicked(TransferAction(kind: taToggleDestinations, arg1: fileId)), styles = style({"width": "full", "height": "20"})),
              text(outgoingSubtitle(group), key = "feed-out-sub-" & $idx, styles = style({"width": "full", "height": "18"}))
            ], key = "feed-out-info-" & $idx, styles = style({"width": "full", "flex_grow": "1", "gap": "2"})),
            leaf.button((if expanded: "收起去向" else: "查看去向 ›"), key = "feed-out-dest-" & $idx,
              onClick = transfer.clicked(TransferAction(kind: taToggleDestinations, arg1: fileId)),
              styles = style({"width": "92", "height": "30"}))
          ], key = "feed-out-row-" & $idx, styles = style({"width": "full", "height": "40",
            "gap": "10", "justify": "between", "align": "center"}))
        ]
        if active.hasRow:
          let pct = progressPercent(active.row.sent, active.row.total)
          if pct >= 0:
            cardChildren.add(standard.progress(pct, key = "feed-out-progress-" & $idx))
        if expanded:
          cardChildren.add(standard.separator(key = "feed-out-sep-" & $idx))
          cardChildren.add(text("发送去向", key = "dest-heading-" & $idx,
            styles = style({"width": "full", "height": "20"})))
          for rIdx, drow in group.rows:
            let rowId = drow.id
            let rowPin = drow.pin
            let cancelKey = rowId & "\0" & rowPin
            let confirmingStop = drow.cancelable and transfer.pendingCancelKey == cancelKey
            var actionBtns: seq[Node] = @[]
            if confirmingStop:
              actionBtns.add(leaf.button("确认停止", key = "dest-confirm-" & $idx & "-" & $rIdx,
                onClick = transfer.clicked(TransferAction(kind: taConfirmCancelDelivery, arg1: rowId, arg2: rowPin)),
                styles = style({"width": "78", "height": "28"})))
              actionBtns.add(leaf.button("暂不停止", key = "dest-keep-" & $idx & "-" & $rIdx,
                onClick = transfer.clicked(TransferAction(kind: taDismissCancelDelivery)),
                styles = style({"width": "78", "height": "28"})))
            elif drow.cancelable:
              actionBtns.add(leaf.button("停止", key = "dest-stop-" & $idx & "-" & $rIdx,
                onClick = transfer.clicked(TransferAction(kind: taAskCancelDelivery, arg1: rowId, arg2: rowPin)),
                styles = style({"width": "60", "height": "28"})))
            cardChildren.add(row(@[
              column(@[
                text(drow.device, key = "dest-dev-" & $idx & "-" & $rIdx, styles = style({"width": "full", "height": "18"})),
                text(rowDetail(drow), key = "dest-detail-" & $idx & "-" & $rIdx, styles = style({"width": "full", "height": "18"}))
              ], key = "dest-info-" & $idx & "-" & $rIdx, styles = style({"width": "full", "flex_grow": "1", "gap": "2"}))
            ] & actionBtns, key = "dest-row-" & $idx & "-" & $rIdx, styles = style({"width": "full", "height": "38",
              "gap": "6", "justify": "between", "align": "center"})))
            if drow.status in ["sending", "confirming"]:
              let rPct = progressPercent(drow.sent, drow.total)
              if rPct >= 0:
                cardChildren.add(standard.progress(rPct, key = "dest-prog-" & $idx & "-" & $rIdx))
            if confirmingStop:
              cardChildren.add(text("仅停止向「" & drow.device & "」发送「" & drow.name & "」，不影响其他文件或设备，也无法撤回对方已收到的文件。",
                key = "dest-confirm-note-" & $idx & "-" & $rIdx, styles = style({"width": "full", "height": "20"})))
          cardChildren.add(text("停止发送不会撤回对方已收到的文件。", key = "dest-foot-" & $idx,
            styles = style({"width": "full", "height": "18"})))
        scrollItems.add(settingsCard("feed-out-" & $idx, cardChildren, gap = "6"))

  @[
    row(@[
      text("传输", key = "transfer", styles = style({"width": "full", "flex_grow": "1", "height": "28"})),
      leaf.button("我的设备 ›", key = "transfer-devices",
        onClick = transfer.clicked(TransferAction(kind: taOpenDevices)),
        styles = style({"width": "98", "height": "30"}))
    ], key = "transfer-header", styles = style({"width": "full", "height": "30", "gap": "12",
      "justify": "between", "align": "center"})),
    row(statusChildren, key = "transfer-status-row", styles = style({"width": "full", "height": "30",
      "gap": "10", "justify": "between", "align": "center"})),
    standard.scrollArea(
      standard.scrollAreaContent(scrollItems, key = "transfer-scroll-content"),
      height = 250.0, key = "transfer-scroll")
  ]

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
    standard.separator(key = "footer-divider"),
    standard.cardDescription(trayLabel, key = "tray"),
    leaf.button("退出拾光", key = "quit", onClick = quit,
      styles = style({"width": "full", "height": "34"}))
  ], key = "sidebar", styles = style({"width": $settingsSidebarWidth, "height": "full",
    "padding": "14", "gap": "8"}))
  let bodyChildren = case activeTab
    of stGeneral:
      generalPage(chord, recording, status, trayReady, toggleRecording, startup, startupError, onStartup)
    of stTransfer:
      transferPage(transfer)
    of stUpdate:
      updatePage(update)
  let body = column(bodyChildren, key = "body", styles = style({"width": "full",
    "height": "full", "flex_grow": "1", "padding": "16", "gap": "12"}))
  column(@[
    captionRow,
    standard.separator(key = "caption-divider"),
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
