## Standalone Windows fixture for the production Leaf settings tree and Win32
## painting. Live-power mode uses the native sharing switch with an unpaired,
## isolated test store. Outgoing rows in the fixture remain synthetic.
import std/[os, strutils, times]
import leaf
import leaf/[native_layout, ui_thread]
import leaf/backends/win32/[api, backend, calls, host]
import ../src/[settings_view, transfer_model]
import ../src/shiguang as appHost

proc SGNative(root: cstring): cint {.cdecl, importc.}
proc SGState(): cstring {.cdecl, importc.}
proc SGFree(value: pointer) {.cdecl, importc.}
proc SGClose() {.cdecl, importc.}
proc SGActive(): cint {.cdecl, importc.}
proc CoInitializeEx(reserved: pointer, flags: uint32): int32 {.stdcall, importc, dynlib: "ole32".}
proc CoUninitialize() {.stdcall, importc, dynlib: "ole32".}
proc PostQuitMessage(code: int32) {.stdcall, importc, dynlib: "user32".}
proc sg_settings_dark(): cint {.cdecl, importc.}
proc sg_start(): cint {.cdecl, importc.}
proc sg_stop() {.cdecl, importc.}
proc sg_ready(background: cint) {.cdecl, importc.}

var fixture: TransferUi
var showEmpty: bool
var livePower: bool
var refreshPower: proc()

proc readNativeState(): TransferState =
  let raw = SGState()
  doAssert raw != nil
  defer: SGFree(raw)
  parseTransferState($raw)

proc fixtureState(receipts: TransferState): TransferUi =
  let stamp = now()
  let today = stamp.toTime.toUnix
  let yesterday = (stamp - 1.days).toTime.toUnix
  let laptop = repeat("b", 64)
  let phone = repeat("c", 64)
  result.state = receipts
  result.state.pin = ""
  result.state.on = not showEmpty and not livePower
  result.pairMode = "lan"
  if showEmpty:
    result.state.items = @[]
    return
  result.state.peers = @[PeerInfo(pin: laptop, address: "书房笔记本", mode: "lan"),
    PeerInfo(pin: phone, address: "小白的手机", mode: "lan")]
  result.state.outgoing = @[
    DeliveryRow(fileId: "zip", id: "zip-laptop", pin: laptop, name: "西湖旅拍原片.zip",
      status: "sending", total: 100_000_000, sent: 32_000_000, created: today + 10, cancelable: true),
    DeliveryRow(fileId: "zip", id: "zip-phone", pin: phone, name: "西湖旅拍原片.zip",
      status: "waiting", total: 100_000_000, created: today + 10, cancelable: true),
    DeliveryRow(fileId: "pdf", id: "pdf-laptop", pin: laptop, name: "杭州城市漫步指南.pdf",
      status: "received", total: 56_789, created: today),
    DeliveryRow(fileId: "pdf", id: "pdf-phone", pin: phone, name: "杭州城市漫步指南.pdf",
      status: "received", total: 56_789, created: today),
    DeliveryRow(fileId: "doc", id: "doc-laptop", pin: laptop, name: "杭州两日行程单.docx",
      status: "received", total: 5_432, created: yesterday),
    DeliveryRow(fileId: "long", id: "long-laptop", pin: laptop,
      name: "一个用来验证中间省略并保留扩展名的非常长的Windows文件名附带项目最终审核材料版本1234567890.docx",
      status: "error", total: 1024, created: yesterday - 24*3600, cancelable: true, retryable: true)
  ]
  if livePower: result.state.outgoing[1].status = "paused"
  for it in result.state.items.mitems:
    it.source = phone
    if it.name == "雷峰塔下的晚霞.png": it.created = today + 5
    else:
      it.created = yesterday + 5
      result.savedInbox.add(it.id)

let Fixture = defineComponent[tuple[], State[TransferUi]]("TransferFixture",
  proc(ctx: MountContext, props: tuple[]): State[TransferUi] =
    ctx.state(fixture, snapshot = proc(ui: TransferUi): TransferUi = ui),
  proc(ctx: ComponentContext, props: tuple[], state: State[TransferUi]): UiDescription =
    var ui = ctx.value(state)
    if livePower:
      let wasOn = ui.state.on
      refreshPower = proc() =
        let on = SGActive() != 0
        if on == wasOn: return
        let nativeState = readNativeState()
        discard state.update(proc(old: TransferUi): TransferUi =
          result = old
          result.state.on = nativeState.on
          result.state.notice = nativeState.notice)
        echo "Native sharing active=", on
        flushFile(stdout)
    ui.onAction = proc(action: TransferAction) =
      discard state.update(proc(old: TransferUi): TransferUi =
        result = old
        echo "action ", action.kind
        case action.kind
        of taPowerOn, taPowerOff:
          if livePower:
            var nativePower: TransferUi
            nativePower.handleTransfer(action)
            result.state.on = nativePower.state.on
            result.state.notice = nativePower.state.notice
            result.feedback = nativePower.feedback
            echo "Native sharing active=", SGActive() != 0
          else:
            result.state.on = action.kind == taPowerOn
        of taPauseDelivery, taResumeDelivery, taRetryDelivery, taConfirmCancelDelivery:
          for r in result.state.outgoing.mitems:
            if r.id != action.arg1 or r.pin != action.arg2: continue
            r.status = case action.kind
              of taPauseDelivery: "paused"
              of taResumeDelivery, taRetryDelivery: "waiting"
              else: "cancelled"
            if action.kind == taConfirmCancelDelivery:
              r.cancelable = false
              result.pendingCancelKey = ""
        else: result.handleTransfer(action)
        if action.kind == taExportInbox:
          echo "export observed: ", (if result.feedback == "文件已保存": "saved"
            elif result.feedback.len == 0: "cancelled" else: "error")
        flushFile(stdout))
    host(settingsView(0, false, "", true, nil, proc(e: Event) = PostQuitMessage(0),
      close = proc(e: Event) = PostQuitMessage(0), transfer = ui, activeTab = stTransfer)))

proc main(): int =
  doAssert paramCount() in 1..2, "pass the synthetic receipt root and optional empty or live-power argument"
  showEmpty = paramCount() == 2 and paramStr(2) == "empty"
  livePower = paramCount() == 2 and paramStr(2) == "live-power"
  if livePower: doAssert sg_start() == 0
  defer:
    refreshPower = nil
    if livePower: sg_stop()
  doAssert CoInitializeEx(nil, 2) >= 0
  defer: CoUninitialize()
  doAssert SGNative(paramStr(1).cstring) == 1
  defer: SGClose()
  let receipts = readNativeState()
  doAssert receipts.items.len == 2 and receipts.peers.len == 0
  fixture = fixtureState(receipts)
  let root = app(Fixture, title = settingsTitle, width = settingsWidth, height = settingsHeight)
    .withNativeTheme(resolveNativeTheme(settingsTheme, systemDark = sg_settings_dark() != 0))
  let activity = newUiScopeActivity()
  let guarded = guardUiApplication(root, proc(): uint64 = uint64(GetCurrentThreadId()), activity)
  let runtime = newRuntime(guarded)
  defer: runtime.closeRuntime()
  var hostCalls = systemWin32Calls()
  if livePower:
    let dialogMessage = hostCalls.dialogMessage
    hostCalls.dialogMessage = proc(root: HWND, message: ptr MSG): BOOL =
      if message.hwnd == root and message.message == WM_APP + 22 and refreshPower != nil:
        try:
          runtime.uiTask(proc() = refreshPower())
        except Exception as error:
          stderr.writeLine(error.msg)
          PostQuitMessage(1)
        return 1
      dialogMessage(root, message)
  let window = createHost(settingsTitle, DipSize(width: settingsWidth, height: settingsHeight),
    theme = root.nativeTheme, calls = hostCalls)
  defer: window.destroyHost()
  window.setStartupScope(proc(): bool = activity.busy or runtime.installingUpdate or runtime.installingHook)
  let native = newWin32Backend(window, renderer = root.canvasRenderer)
  let session = appHost.attachSettingsBackend(native, runtime)
  native.bindSession(session)
  window.bindSession(session, proc(): bool = activity.busy)
  var sync = SettingsStyleSync()
  appHost.bindSettingsSafeTick(window, native, runtime, addr sync)
  doAssert appHost.sg_bind_settings(window.windowHandle()) != 0
  if livePower: sg_ready(0)
  discard ShowWindow(window.windowHandle(), 5)
  result = window.pump()

quit(main())
