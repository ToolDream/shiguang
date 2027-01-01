when not (defined(windows) and defined(amd64)):
  {.error: "拾光截图的桌面应用需要 Windows x64".}

import leaf
import leaf/ui as standard
import leaf/ui_contract
import std/[options, os, strutils]
import settings_view, transfer_model, update_bridge
import leaf/[native_layout, native_theme, styles, ui_thread]
import leaf/backends/win32/[api, backend, calls, host]

{.compile: "crop.c".}
{.compile: "editor.c".}
{.compile: "editor_win.c".}
{.compile: "desktop_win.c".}
{.compile: "export_win.c".}
# Set the Windows 10 target explicitly so older MinGW headers declare Leaf's SRW lock APIs.
{.passC: "-D_WIN32_WINNT=0x0a00".}
{.passL: "build/sharing.a -lwinmm -lntdll -lws2_32 -luser32 -lgdi32 -lmsimg32 -ldwmapi -lcomctl32 -lshell32 -ladvapi32 -lole32 -luuid -lwindowscodecs".}

const desktopWinHeader = block:
  let p = currentSourcePath().replace('\\', '/')
  p[0 .. p.rfind('/')] & "desktop_win.h"
{.push cdecl, importc, header: desktopWinHeader.}
proc sg_start(): cint
proc sg_stop()
proc sg_bind_settings*(window: HWND): cint
proc sg_ready(background: cint)
proc sg_startup_state(): cint
proc sg_set_startup(enable: cint): cint
proc sg_after_dispatch()
proc sg_update_set_available(available: cint)
proc sg_update_notice(message: WideCString)
proc sg_update_can_restart(): cint
proc sg_update_ui_ready(): cint
proc sg_update_exit()
proc sg_hotkey(): uint32
proc sg_set_hotkey(chord: uint32): cint
proc sg_record_hotkey(recording: cint): cint {.discardable.}
proc sg_settings_caption(action: cint)
proc sg_style_settings()
proc sg_settings_dark(): cint
proc sg_high_contrast(): cint
proc sg_is_select_popup_dc(dc: HDC): cint
proc sg_settings_popup_color(slot: cint): uint32
proc sg_sharing_state(): cstring
proc sg_sharing_control(command: cstring): cstring
proc sg_sharing_free(p: pointer)
proc sg_sharing_copy_text(value: cstring): cint
proc sg_sharing_export(id: cstring): cint
proc sg_sharing_random_key(key: ptr char): cint
proc sg_sharing_edit_key(key: ptr char): cint
proc sg_exit()
proc sg_confirm_exit()
proc sg_fatal(message: cstring)
{.pop.}

proc isChild(root, window: HWND): BOOL {.
  stdcall, dynlib: "user32.dll", importc: "IsChild", raises: [].}

const
  recordMessage = WM_APP + 20
  trayMessage = WM_APP + 21
  updateMessage = WM_APP + 22
  updateConfirmMessage = WM_APP + 23
  transferMessage = WM_APP + 24
var recordKey: proc(chord: uint32)
var trayState: proc(ready: bool)
var updateState: proc(snapshot: UpdateSnapshot, feedback: Option[UpdateFeedback])
var postUpdateAction: proc(action: UpdateAction): bool

var transferTick: proc(openPage: bool)

proc consumeSharing(raw: cstring): string =
  if raw != nil:
    try: result = $raw
    finally: sg_sharing_free(raw)

proc readTransfer(): TransferState = parseTransferState(consumeSharing(sg_sharing_state()))

proc resetPairDraft(t: var TransferUi) =
  t.pairMode = "lan"
  t.pairAddr = ""
  t.pairPin = ""
  t.pairKey = ""
  t.pairPermit = ""
  t.pairVerified = false
  inc t.pairResetToken

proc handleTransfer*(t: var TransferUi, a: TransferAction) =
  var request: string
  t.feedback = ""
  case a.kind
  of taPowerOn: request = simpleActionJson("on")
  of taPowerOff:
    request = simpleActionJson("off")
    t.pairStep = psDevices
    t.resetPairDraft()
  of taOpenDevices: t.showDevices = true
  of taCloseDevices:
    t.showDevices = false
    t.pairStep = psDevices
    t.resetPairDraft()
    t.pendingRevokePin = ""
  of taAddDevice:
    if t.state.on and not t.state.stopPending:
      t.resetPairDraft()
      t.showDevices = true
      t.pairStep = psChoose
      t.pendingRevokePin = ""
  of taBackToDevices:
    t.pairStep = psDevices
    t.resetPairDraft()
  of taManualDevice:
    if t.state.on and not t.state.stopPending and t.pairStep == psChoose:
      t.resetPairDraft()
      t.pairStep = psDetails
  of taOpenDetails, taCloseDetails:
    t.detailKey = if a.kind == taOpenDetails: a.arg1 else: ""
    t.pendingCancelKey = ""
  of taPauseDelivery, taResumeDelivery:
    if not t.state.on or t.state.stopPending: return
    for r in t.state.outgoing:
      if r.id == a.arg1 and r.pin == a.arg2 and "out:" & r.fileId == t.detailKey and r.cancelable:
        let pause = a.kind == taPauseDelivery
        if pause != (r.status == "paused"): request = pauseDeliveryJson(r.id, r.pin, pause)
        break
  of taRetryDelivery:
    if not t.state.on or t.state.stopPending: return
    for r in t.state.outgoing:
      if r.id == a.arg1 and r.pin == a.arg2 and "out:" & r.fileId == t.detailKey and r.retryable:
        request = retryDeliveryJson(r.id, r.pin)
        break
  of taAskCancelDelivery, taConfirmCancelDelivery:
    let key = a.arg1 & "\0" & a.arg2
    for r in t.state.outgoing:
      if r.id == a.arg1 and r.pin == a.arg2 and "out:" & r.fileId == t.detailKey and r.cancelable:
        if a.kind == taAskCancelDelivery: t.pendingCancelKey = key
        elif t.pendingCancelKey == key:
          t.pendingCancelKey = ""
          request = cancelDeliveryJson(r.id, r.pin)
        break
  of taDismissCancelDelivery: t.pendingCancelKey = ""
  of taExportInbox:
    case sg_sharing_export(a.arg1.cstring)
    of 0:
      if a.arg1 notin t.savedInbox: t.savedInbox.add(a.arg1)
      t.feedback = "文件已保存"
    of 1: discard # user cancelled
    of 2: t.feedback = "目标已存在，未覆盖"
    else: t.feedback = "无法保存文件"
  of taCopyPin, taCopyKey, taCopyPermit:
    let val = case a.kind
      of taCopyPin: t.state.pin
      of taCopyKey: t.pairKey
      else: t.pairPermit
    t.feedback = if val.len > 0 and sg_sharing_copy_text(val.cstring) != 0: "已复制" else: "未能复制"
  of taSelectFound:
    if t.state.on and not t.state.stopPending and t.pairStep == psChoose:
      t.resetPairDraft()
      t.pairStep = psDetails
      t.pairPin = a.arg1
      t.pairAddr = a.arg2
  of taModeChange:
    t.pairMode = a.arg1
  of taEditAddr: t.pairAddr = a.arg1
  of taEditPin: t.pairPin = a.arg1
  of taEditKey, taGenerateKey:
    var buf: array[65, char]
    if a.kind == taEditKey:
      for i, c in t.pairKey: buf[i] = c
      if sg_sharing_edit_key(addr buf[0]) == 0: return
    elif sg_sharing_random_key(addr buf[0]) == 0:
      t.feedback = "无法生成随机密钥"
      return
    t.pairKey = $cast[cstring](addr buf[0])
  of taToggleVerify:
    t.pairVerified = a.flag and isHex64(t.pairPin.strip())
    if a.flag and not t.pairVerified: t.feedback = "请先核对完整的 64 位指纹"
  of taDerivePermit:
    if t.pairMode == "relay": request = permitJson(t.pairKey)
  of taApprovePeer:
    if not t.pairVerified or not isHex64(t.pairPin.strip()):
      t.feedback = "请先核对对方完整的 64 位指纹并勾选确认"
    else: request = approveJson(t.pairPin.strip(), t.pairAddr.strip(), t.pairMode, t.pairKey)
  of taAskRevokePeer: t.pendingRevokePin = a.arg1
  of taDismissRevokePeer: t.pendingRevokePin = ""
  of taConfirmRevokePeer:
    if t.pendingRevokePin == a.arg1:
      request = revokeJson(a.arg1)
      t.pendingRevokePin = ""
  if a.kind in {taModeChange,taEditKey,taGenerateKey}: t.pairPermit = ""
  if a.kind in {taModeChange,taEditAddr,taEditPin,taEditKey,taGenerateKey}: t.pairVerified = false
  if request.len > 0:
    let reply = parseControlReply(consumeSharing(sg_sharing_control(request.cstring)))
    if not reply.ok: t.feedback = reply.error
    elif a.kind == taRetryDelivery: t.feedback = "已请求与该设备同步"
    elif a.kind == taDerivePermit: t.pairPermit = reply.permit
    elif a.kind == taApprovePeer:
      t.feedback = "已批准设备，等待双方同步"
      t.pairStep = psDevices
      t.resetPairDraft()
    t.state = readTransfer()

type SettingsState = object
  chord: uint32
  recording: bool
  status: string
  trayReady: bool
  startup: cint
  startupError: bool
  updates: UpdateSnapshot
  updateFeedback: UpdateFeedback
  channelOpen: bool
  activeTab: SettingsTab
  transfer: TransferUi
  dark: bool

func snapshotSettings(model: SettingsState): SettingsState =
  # Nim copies the value fields (including sequences); callbacks belong only to the rendered view.
  result = model
  result.transfer.onAction = nil

let Settings* = defineComponent[tuple[], State[SettingsState]]("Settings",
  proc(ctx: MountContext, props: tuple[]): State[SettingsState] =
    ctx.state(SettingsState(chord: sg_hotkey(), startup: sg_startup_state(),
      updates: updateSnapshot(), dark: sg_settings_dark() != 0), snapshot = snapshotSettings),
  proc(ctx: ComponentContext, props: tuple[], session: State[SettingsState]): UiDescription =
    let model = ctx.value(session)
    trayState = proc(ready: bool) =
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.trayReady = ready
        result.startup = sg_startup_state()
        result.dark = sg_settings_dark() != 0)
    updateState = proc(snapshot: UpdateSnapshot, feedback: Option[UpdateFeedback]) =
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.updates = snapshot
        result.updateFeedback = nextUpdateFeedback(old.updateFeedback, old.updates, snapshot, feedback)
        if snapshot.phase == upRestarting: result.channelOpen = false)
    let onChannelOpen: Callback = proc(e: Event) =
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.channelOpen = e.open)
    let onUpdateAction = proc(action: UpdateAction) =
      # The bridge may notify synchronously. Handle the command after Leaf's event.
      if postUpdateAction == nil or not postUpdateAction(action):
        discard session.update(proc(old: SettingsState): SettingsState =
          result = old
          result.updateFeedback = updateActionFeedback(action, false))
    let toggleStartup: Callback = proc(e: Event) =
      let ok = sg_set_startup(cint(e.checked)) != 0
      let actual = sg_startup_state()
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.startup = actual
        result.startupError = not ok or actual != cint(e.checked))
    let toggleRecording: Callback = proc(e: Event) =
      if model.recording:
        sg_record_hotkey(0)
        recordKey = nil
        discard session.update(proc(old: SettingsState): SettingsState =
          result = old
          result.recording = false
          result.status = "")
      elif sg_record_hotkey(1) == 0:
        discard session.update(proc(old: SettingsState): SettingsState =
          result = old
          result.status = "无法开始录入，请重新打开设置后再试。")
      else:
        recordKey = proc(chord: uint32) =
          sg_record_hotkey(0)
          recordKey = nil
          let status =
            if chord == 0: ""
            else:
              let outcome = sg_set_hotkey(chord)
              shortcutFeedback(outcome, sg_hotkey())
          discard session.update(proc(old: SettingsState): SettingsState =
            result = old
            result.chord = sg_hotkey()
            result.recording = false
            result.status = status)
        discard session.update(proc(old: SettingsState): SettingsState =
          result = old
          result.recording = true
          result.status = "")
    let onSelectTab = proc(tab: SettingsTab) =
      if tab == model.activeTab: return
      if model.recording:
        sg_record_hotkey(0)
        recordKey = nil
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.transfer = TransferUi(pairMode: "lan", savedInbox: old.transfer.savedInbox)
        if tab == stTransfer: result.transfer.state = readTransfer()
        result.activeTab = tab
        result.channelOpen = false
        if old.recording:
          result.recording = false
          result.status = "")
    transferTick = proc(openPage: bool) =
      if openPage and model.activeTab != stTransfer:
        onSelectTab(stTransfer)
      elif model.activeTab == stTransfer:
        let next = readTransfer()
        if next != model.transfer.state or openPage:
          discard session.update(proc(old: SettingsState): SettingsState =
            result = old
            if openPage:
              result.transfer = TransferUi(pairMode: "lan", savedInbox: old.transfer.savedInbox)
            result.transfer.state = next)
    var transferView = model.transfer
    transferView.onAction = proc(action: TransferAction) =
      var next = model.transfer
      handleTransfer(next, action)
      discard session.update(proc(old: SettingsState): SettingsState =
        result = old
        result.transfer = next)
    let view = settingsView(model.chord, model.recording, model.status, model.trayReady,
      toggleRecording, proc(e: Event) = sg_confirm_exit(),
      proc(e: Event) = sg_settings_caption(0),
      proc(e: Event) = sg_settings_caption(1),
      startup = model.startup, startupError = model.startupError, onStartup = toggleStartup,
      update = UpdateUi(snapshot: model.updates, feedback: model.updateFeedback.message,
        channelOpen: model.channelOpen, onChannelOpen: onChannelOpen, onAction: onUpdateAction),
      transfer = transferView, activeTab = model.activeTab, onSelectTab = onSelectTab)
    host(standard.theme((if model.dark: UiColorMode.dark else: UiColorMode.light), view)))

proc requestUpdateRestart*(): bool =
  ## All UI surfaces use this gate, not restartForUpdate directly.
  if restartForUpdate(sg_update_can_restart() != 0):
    sg_update_exit()
    return true

proc attemptAutomaticUpdate*(): bool =
  ## Runs once per timer turn. A verified, authorized install first stays visible and
  ## cancellable for a few seconds, then restarts as soon as screenshots, annotation,
  ## saving or hotkey recording ended. A posted cancel is dispatched before this turn
  ## whenever it was posted earlier; the authorization is re-checked inside the gate,
  ## and a failed helper keeps the verified stage for the manual action.
  let snapshot = updateSnapshot()
  if snapshot.phase != upReady or not snapshot.installReady: return false
  if not autoInstallDue(): return false
  if sg_update_can_restart() == 0: return false
  if requestUpdateRestart(): return true
  if updateSnapshot().result == rrInstallFailed:
    let reason = checkFailureText(updateSnapshot().failure)
    sg_update_notice(newWideCString(if reason.len != 0: reason
      else: "自动更新未能启动，可稍后在设置或托盘手动重启更新。"))
  false

proc currentSelectPopupColors(): SelectPopupColors {.raises: [].} =
  SelectPopupColors(
    surface: sg_settings_popup_color(0),
    active: sg_settings_popup_color(1),
    border: sg_settings_popup_color(2),
    ink: sg_settings_popup_color(3),
    activeInk: sg_settings_popup_color(4),
    muted: sg_settings_popup_color(5))

proc installSelectPopupCalls*(calls: var Win32Calls) =
  ## Leaf's select_host paints its owned LeafSelectPopup-* window from the window
  ## theme palette, which is already the official Pine Paper colors in light/dark.
  ## Only Windows High Contrast still needs replacing: that paint path has no
  ## high-contrast gate, so its DC colors become live settings_colors (system
  ## colors). Leaf's input, focus, selection, and UIA handling stay untouched.
  let leafLight = palette(leafLight)
  let leafDark = palette(leafDark)
  let baseBrush = calls.setDCBrushColor
  let baseText = calls.setTextColor
  let basePen = calls.setDCPenColor
  var state = SelectPopupRemap()
  calls.setDCBrushColor = proc(dc: HDC, color: DWORD): DWORD =
    if sg_high_contrast() != 0 and sg_is_select_popup_dc(dc) != 0:
      let mapped = remapSelectBrush(state, uint32(color), leafLight, leafDark, currentSelectPopupColors())
      return baseBrush(dc, DWORD(mapped))
    baseBrush(dc, color)
  calls.setTextColor = proc(dc: HDC, color: DWORD): DWORD =
    if sg_high_contrast() != 0 and sg_is_select_popup_dc(dc) != 0:
      let mapped = remapSelectInk(state, uint32(color), leafLight, leafDark, currentSelectPopupColors())
      return baseText(dc, DWORD(mapped))
    baseText(dc, color)
  calls.setDCPenColor = proc(dc: HDC, color: DWORD): DWORD =
    if sg_high_contrast() != 0 and sg_is_select_popup_dc(dc) != 0:
      let mapped = remapSelectInk(state, uint32(color), leafLight, leafDark, currentSelectPopupColors())
      return basePen(dc, DWORD(mapped))
    basePen(dc, color)

proc attachSettingsBackend*(native: Win32Backend, runtime: Runtime): auto =
  result = native.attachWin32Backend(runtime)
  # Native attachment has checked the initial tree and now validates changed
  # hosts strictly. Retire our startup validator before processing events.
  runtime.setValidator(nil)

proc bindSettingsSafeTick*(window: Win32Host, native: Win32Backend, runtime: Runtime,
                           sync: ptr SettingsStyleSync) =
  window.setSafeTick(proc() =
    runSettingsSafeTick(sync[],
      proc() = native.safeListTurn(),
      proc(): uint64 = runtime.acceptedRevision,
      proc() {.raises: [].} = sg_style_settings()))

proc runSettingsHost(background, confirming: bool): int =
  let application = app(Settings, title = settingsTitle, width = settingsWidth, height = settingsHeight)
    # Leaf's official Pine Paper preset; the window root follows the Windows light/dark mode.
    .withTheme(settingsTheme, systemDark = sg_settings_dark() != 0)
  defer:
    recordKey = nil
    trayState = nil
    updateState = nil
    transferTick = nil
    postUpdateAction = nil
    sg_record_hotkey(0)
  let activity = newUiScopeActivity()
  let guarded = guardUiApplication(application, proc(): uint64 = uint64(GetCurrentThreadId()), activity)
  let runtime = newRuntime(guarded, validator = proc(snapshot: Snapshot) = validateProps(snapshot.root))
  defer: runtime.closeRuntime()

  var hostCalls = systemWin32Calls()
  var settingsError: ref Exception
  var styleSync = SettingsStyleSync()
  proc syncSettingsStyleNow(force = false) {.raises: [].} =
    styleSync.syncSettingsStyle(runtime.acceptedRevision,
      proc() {.raises: [].} = sg_style_settings(), force = force)
  proc applyUpdate(snapshot: UpdateSnapshot, feedback = none(UpdateFeedback)) =
    sg_update_set_available(cint(snapshot.phase == upReady))
    if updateState != nil:
      runtime.uiTask(proc() = updateState(snapshot, feedback))
      syncSettingsStyleNow(force = true)

  proc handleUpdateAction(action: UpdateAction; fromTray: bool) =
    let busy = action == uaRestart and sg_update_can_restart() == 0
    let accepted = case action
      of uaStable, uaTest:
        let desired = if action == uaStable: ucStable else: ucTest
        updateSnapshot().settings.channel == desired or changeUpdateChannel(desired)
      of uaAutoOff, uaAutoOn:
        let desired = action == uaAutoOn
        updateSnapshot().settings.autoDownload == desired or changeAutoDownload(desired)
      of uaDownload: downloadUpdate()
      of uaRestart: requestUpdateRestart()
      of uaCheck: checkForUpdates()
      of uaCancelAutoInstall: cancelUpdateAutoInstall()
    if action == uaRestart and accepted: return
    let snapshot = updateSnapshot()
    if action == uaRestart and not busy and snapshot.result == rrInstallFailed and
        checkFailureText(snapshot.failure).len != 0:
      if fromTray: sg_update_notice(newWideCString(checkFailureText(snapshot.failure)))
      return
    let feedback = updateActionFeedback(action, accepted, busy)
    applyUpdate(snapshot, some(feedback))
    if fromTray and feedback.message.len > 0: sg_update_notice(newWideCString(feedback.message))
  proc finishRecording(chord: uint32) {.raises: [].} =
    if recordKey == nil: return
    let finish = recordKey
    try:
      runtime.uiTask(proc() = finish(chord))
      syncSettingsStyleNow(force = true)
    except Exception as error:
      settingsError = error
      sg_exit()
  # Leaf owns the settings HWND; the tray alone decides when to reveal it.
  hostCalls.showWindow = proc(window: HWND, command: int32): BOOL = 0
  let dispatchMessage = hostCalls.dispatchMessage
  hostCalls.dispatchMessage = proc(message: ptr MSG): LRESULT =
    let before = runtime.acceptedRevision
    result = dispatchMessage(message)
    if runtime.acceptedRevision != before: syncSettingsStyleNow()
    sg_after_dispatch()
  var settingsWindow: HWND
  var confirmationTurn = 0
  let dialogMessage = hostCalls.dialogMessage
  hostCalls.dialogMessage = proc(root: HWND, message: ptr MSG): BOOL =
    # Keep the dialog manager from consuming Escape/clicks on the capture overlay.
    if confirming and message.hwnd == settingsWindow and message.message == updateConfirmMessage:
      try:
        case confirmationTurn
        of 0:
          confirmationTurn = 1
          if not signalUpdateReady() or PostMessageW(settingsWindow, updateConfirmMessage, 0, 0) == 0:
            raise newException(IOError, "update startup release failed")
        of 1:
          confirmationTurn = 2
          if not signalUpdateAck():
            raise newException(IOError, "update startup acknowledgment failed")
        else: discard
      except Exception as error:
        settingsError = error
        sg_update_exit()
      return 1
    if message.hwnd == settingsWindow and message.message == transferMessage:
      if transferTick != nil:
        try:
          runtime.uiTask(proc() = transferTick(true))
          syncSettingsStyleNow()
        except Exception as error:
          settingsError = error
          sg_exit()
      return 1
    if message.hwnd == settingsWindow and message.message == updateMessage:
      if confirming and confirmationTurn < 2: return 1
      try:
        case message.wParam
        of 0:
          if transferTick != nil and IsWindowVisible(settingsWindow) != 0:
            runtime.uiTask(proc() = transferTick(false))
            syncSettingsStyleNow()
          tickUpdates()
          discard attemptAutomaticUpdate()
        of 1: handleUpdateAction(uaRestart, fromTray = true)
        else:
          if message.wParam in WPARAM(2)..WPARAM(2 + ord(high(UpdateAction))):
            handleUpdateAction(UpdateAction(message.wParam - 2), fromTray = false)
      except Exception as error:
        settingsError = error
        sg_exit()
      return 1
    if message.hwnd == root and message.message == recordMessage:
      finishRecording(uint32(message.wParam))
      return 1
    if message.hwnd == root and message.message == trayMessage:
      if trayState != nil:
        try:
          let ready = message.wParam != 0
          runtime.uiTask(proc() = trayState(ready))
          syncSettingsStyleNow(force = true)
        except Exception as error:
          settingsError = error
          sg_exit()
      return 1
    if message.hwnd != root and (message.hwnd == nil or isChild(root, message.hwnd) == 0):
      return 0
    let before = runtime.acceptedRevision
    result = dialogMessage(root, message)
    if runtime.acceptedRevision != before: syncSettingsStyleNow()
  let window = createHost(application.title,
    DipSize(width: float64(application.width), height: float64(application.height)),
    calls = hostCalls, theme = application.nativeTheme)
  defer: window.destroyHost()
  window.setStartupScope(proc(): bool = activity.busy or runtime.installingUpdate or runtime.installingHook)
  var backendCalls = systemWin32Calls()
  installSelectPopupCalls(backendCalls)
  let native = newWin32Backend(window, calls = backendCalls, renderer = application.canvasRenderer)
  let session = attachSettingsBackend(native, runtime)
  native.bindSession(session)
  window.bindSession(session, proc(): bool = activity.busy)
  bindSettingsSafeTick(window, native, runtime, addr styleSync)
  if sg_bind_settings(window.windowHandle()) == 0:
    raise newException(OSError, "无法绑定设置窗口。")
  settingsWindow = window.windowHandle()
  postUpdateAction = proc(action: UpdateAction): bool =
    PostMessageW(settingsWindow, updateMessage, WPARAM(2 + ord(action)), 0) != 0
  applyUpdate(updateSnapshot())
  observeUpdates(proc(snapshot: UpdateSnapshot) = applyUpdate(snapshot))
  defer: observeUpdates(nil)
  sg_ready(cint(background or confirming))
  if confirming and (sg_update_ui_ready() == 0 or
      PostMessageW(settingsWindow, updateConfirmMessage, 0, 0) == 0):
    return 1
  result = window.pump()
  if settingsError != nil: raise settingsError

proc relaunchDos(): cint {.cdecl, importc: "sg_update_relaunch_dos".}

proc main(): int =
  # The child enters the ordinary startup gate. Confirmation handles stay in this process.
  if paramCount() == 0 and relaunchDos() != 0: return 0
  let background = paramCount() == 1 and paramStr(1) == "--startup"
  let confirming = confirmationMode()
  defer: closeUpdateStartup()
  try:
    if not guardUpdateStartup(): return 0
  except CatchableError as error:
    if not background and not confirming: sg_fatal(error.msg.cstring)
    return 1
  let start = sg_start()
  defer: sg_stop()
  case start
  of 1: return 0
  of 0:
    try:
      initUpdates()
      defer: stopUpdates()
      return runSettingsHost(background, confirming)
    except CatchableError as error:
      if not background and not confirming: sg_fatal(error.msg.cstring)
  else:
    if not background: sg_fatal("无法初始化截图服务。需要 Windows 10 1703 或更新版本。")
  1

when isMainModule:
  quit(main())
