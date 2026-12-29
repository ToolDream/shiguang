import leaf
import leaf/[backend, native_theme, styles]
import leaf/backends/win32/capabilities
import std/[options, strutils, tables, times]
import ../src/[settings_view, transfer_model]

proc find(n: Node, key: string): Node =
  if n.key == key: return n
  for child in n.children:
    let hit = find(child, key)
    if hit != nil: return hit

let state = parseTransferState("""{"On":true,"Outgoing":[{"FileID":"f","ID":"old","Pin":"p","Status":"received"},{"FileID":"f","ID":"current","Pin":"q","Status":"cancelled"}]}""")
let groups = groupOutgoing(state.outgoing, state.peers)
let summary = outgoingSubtitle(groups[0])
doAssert "1 台已收到" in summary and "1 台已停止" in summary, summary
var action: TransferAction
const fixturePin = "0123456789abcdef".repeat(4)
let ui = TransferUi(state: state, showDevices: true, pairKey: "must-not-render",
    onAction: proc(a: TransferAction) = action = a)
proc render(transfer: TransferUi): Node =
  settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = transfer)
proc press(view: Node, key: string) =
  find(view, key).handler(EventKind.click)(Event(kind: click))

let devices = render(ui)
doAssert find(devices, "pair-key") == nil, "no plaintext key edit in Leaf tree"
press(devices, "devices-back")
doAssert action.kind == taCloseDevices
press(devices, "devices-add")
doAssert action.kind == taAddDevice

var local = ui
local.state.on = false
local.state.addresses = @["192.0.2.4:43751"]
doAssert find(render(local), "devices-local-addr").text == "共享未开启"
local.state.on = true
doAssert find(render(local), "devices-local-addr").text == "本机地址：192.0.2.4:43751"
local.state.addresses = @[]
doAssert find(render(local), "devices-local-addr").text == "当前无可用本机局域网地址"

var empty = ui
empty.showDevices = false
empty.state.outgoing = @[]
empty.state.on = false
let off = render(empty)
doAssert find(off, "transfer-empty-title") == nil
doAssert find(off, "transfer-illustration").text == "设备互传"
doAssert find(off, "transfer-empty-desc").text == "开启共享后，截图或复制的文件"
doAssert find(off, "transfer-empty-desc-next").text == "会自动发送给已就绪的设备。"
doAssert find(off, "transfer-add") == nil
find(off, "transfer-power").handler(EventKind.change)(Event(kind: change, checked: true))
doAssert action.kind == taPowerOn
empty.state.on = true
empty.state.warning = "fixture warning"
let on = render(empty)
doAssert find(on, "transfer-warning") != nil and find(on, "transfer-scroll") == nil
doAssert find(on, "transfer-illustration").text == "设备互传"
doAssert find(on, "transfer-setup-hint").text == "后，即可自动发送截图和文件。"
doAssert find(on, "transfer-add").attributes["ui_variant"] == "link"
find(on, "transfer-power").handler(EventKind.change)(Event(kind: change, checked: false))
doAssert action.kind == taPowerOff
press(on, "transfer-add")
doAssert action.kind == taAddDevice
empty.state.peers = @[PeerInfo(pin: fixturePin)]
let pairedEmpty = render(empty)
doAssert find(pairedEmpty, "transfer-illustration") != nil and find(pairedEmpty, "transfer-add") == nil
doAssert find(pairedEmpty, "transfer-empty-desc").text == "截图或复制的文件"
doAssert find(pairedEmpty, "transfer-empty-desc-next").text == "会自动发送给已就绪的设备。"
var unavailable = empty
unavailable.state = TransferState(warning: "读取出错")
let unavailableView = render(unavailable)
doAssert find(unavailableView, "transfer-empty-title").text == "暂时无法读取传输记录"
doAssert find(unavailableView, "transfer-warning") != nil and find(unavailableView, "transfer-illustration") == nil
doAssert not normalizeProps(find(unavailableView, "transfer-power")).control.enabled.get
empty.state.peers = @[]
empty.state.stopPending = true
let stopPending = render(empty)
doAssert find(stopPending, "transfer-add") == nil
doAssert find(stopPending, "transfer-power").text == "重试保存关闭"
press(stopPending, "transfer-power")
doAssert action.kind == taPowerOff

var pairing = ui
pairing.pairStep = psChoose
pairing.state = parseTransferState("""{"On":true,"Found":[{"Pin":"$#","Address":"192.0.2.1:17632"}]}""" %
  fixturePin)
let choose = render(pairing)
press(choose, "devices-manual")
doAssert action.kind == taManualDevice
press(choose, "found-fill-0")
doAssert action.kind == taSelectFound and action.arg1 == fixturePin and action.arg2 == "192.0.2.1:17632"
press(choose, "devices-back")
doAssert action.kind == taBackToDevices
pairing.pairStep = psDetails
pairing.pairPin = fixturePin
pairing.pairMode = "relay"
let details = render(pairing)
doAssert find(details, "pair-pin-preview").text.splitLines.len == 2
pairing.pairPin = "1".repeat(64)
let widePin = render(pairing)
doAssert find(widePin, "pair-pin-preview").text.splitWhitespace.join("") == pairing.pairPin
doAssert not normalizeProps(find(widePin, "pair-approve")).control.enabled.get
pairing.pairPin = fixturePin
doAssert not normalizeProps(find(details, "pair-approve")).control.enabled.get
doAssert find(details, "pair-edit-key") != nil and find(details, "pair-derive-permit") != nil
doAssert find(details, "pair-key") == nil
press(details, "pair-mode-direct")
doAssert action.kind == taModeChange and action.arg1 == "direct"
press(details, "devices-back")
doAssert action.kind == taAddDevice
pairing.pairVerified = true
let verified = render(pairing)
press(verified, "pair-approve")
doAssert action.kind == taApprovePeer

var revoking = ui
revoking.state = parseTransferState("""{"On":true,"Peers":[{"Pin":"$#","Mode":"lan"}]}""" % fixturePin)
press(render(revoking), "peer-revoke-0")
doAssert action.kind == taAskRevokePeer and action.arg1 == fixturePin
revoking.pendingRevokePin = fixturePin
let revoke = render(revoking)
doAssert find(revoke, "peer-revoke-note-0") != nil
press(revoke, "peer-cancel-revoke-0")
doAssert action.kind == taDismissRevokePeer
press(revoke, "peer-confirm-revoke-0")
doAssert action.kind == taConfirmRevokePeer and action.arg1 == fixturePin

var sending = ui
sending.showDevices = false
sending.detailKey = "out:f"
for r in sending.state.outgoing.mitems: r.cancelable = true
let feed = settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = sending)
for i, id in ["old", "current"]:
  find(feed, "dest-stop-" & id & ":" & ["p", "q"][i]).handler(EventKind.click)(Event(kind: click))
  doAssert action.kind == taAskCancelDelivery and action.arg1 == id and action.arg2 == ["p", "q"][i], action.arg1

sending.pendingCancelKey = "old\0p"
let confirm = settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = sending)
doAssert find(confirm, "dest-confirm-current:q") == nil
find(confirm, "dest-confirm-old:p").handler(EventKind.click)(Event(kind: click))
doAssert action.kind == taConfirmCancelDelivery and action.arg1 == "old" and action.arg2 == "p"
sending.pendingCancelKey = ""
sending.state.outgoing[0].status = "paused"
press(render(sending), "dest-pause-old:p")
doAssert action.kind == taResumeDelivery and action.arg1 == "old"
sending.state.outgoing[1].status = "error"
sending.state.outgoing[1].retryable = true
press(render(sending), "dest-retry-current:q")
doAssert action.kind == taRetryDelivery and action.arg1 == "current" and action.arg2 == "q"
var detailOff = sending
detailOff.state.on = false
detailOff.state.outgoing[1].status = "sending"
detailOff.state.outgoing[1].sent = 32
detailOff.state.outgoing[1].total = 100
let detailOffView = render(detailOff)
for key in ["old:p", "current:q"]:
  doAssert find(detailOffView, "dest-prog-" & key) == nil
  doAssert find(detailOffView, "dest-pause-" & key) == nil
  doAssert find(detailOffView, "dest-retry-" & key) == nil
  doAssert find(detailOffView, "dest-power-" & key).text == "开启共享"
  press(detailOffView, "dest-power-" & key)
  doAssert action.kind == taPowerOn
doAssert find(detailOffView, "dest-detail-current:q").text == "共享未开启"
press(detailOffView, "dest-stop-current:q")
doAssert action.kind == taAskCancelDelivery and action.arg1 == "current"
detailOff.pendingCancelKey = "current\0q"
let confirmOff = render(detailOff)
doAssert find(confirmOff, "dest-power-current:q") == nil and find(confirmOff, "dest-power-old:p") != nil
press(confirmOff, "dest-keep-current:q")
doAssert action.kind == taDismissCancelDelivery
press(confirmOff, "dest-confirm-current:q")
doAssert action.kind == taConfirmCancelDelivery and action.arg2 == "q"
detailOff.pendingCancelKey = ""
detailOff.state.on = true
let sharingAgain = render(detailOff)
doAssert find(sharingAgain, "dest-pause-old:p").text == "继续"
doAssert find(sharingAgain, "dest-pause-current:q").text == "暂停"
doAssert find(sharingAgain, "dest-prog-current:q") != nil
press(render(sending), "transfer-detail-back")
doAssert action.kind == taCloseDetails

const longName = "一份非常长而且必须在传输详情显示完整的文件名20261229-final-version-document.docx"
let today = now()
sending.detailKey = ""
sending.state.outgoing[0].name = longName
sending.state.outgoing[0].created = today.toTime.toUnix
sending.state.items = @[InboxItem(id: fixturePin, name: "收件.png", size: 123, source: fixturePin,
  created: (today - 1.days).toTime.toUnix)]
let history = render(sending)
doAssert find(history, "transfer").text == "传输记录"
doAssert find(history, "transfer-date-今天") != nil and find(history, "transfer-date-昨天") != nil
doAssert find(history, "feed-open-out:f").text.startsWith(longName & "\t")
press(history, "feed-open-in:" & fixturePin)
doAssert action.kind == taOpenDetails and action.arg1 == "in:" & fixturePin
press(history, "feed-save-in:" & fixturePin)
doAssert action.kind == taExportInbox and action.arg1 == fixturePin
sending.detailKey = "in:" & fixturePin
let receipt = render(sending)
doAssert find(receipt, "transfer-detail-name").text == "收件.png"
doAssert find(receipt, "transfer-receipt-sender").text.contains(shortPin(fixturePin))
press(receipt, "transfer-detail-save")
doAssert action.kind == taExportInbox
sending.savedInbox = @[fixturePin]
doAssert find(render(sending), "transfer-receipt-sender").text.contains("已保存")
sending.detailKey = "out:f"
doAssert find(render(sending), "transfer-detail-name").text == longName
sending.detailKey = ""
doAssert find(render(sending), "feed-save-in:" & fixturePin) == nil
doAssert progressPercent(high(int64) - 1, high(int64)) == 99
doAssert transferDay(0, today) == "日期未知"
for view in [devices, off, on, pairedEmpty, unavailableView, stopPending, choose, details,
    verified, revoke, feed, confirm, detailOffView, confirmOff, sharingAgain, history, receipt]:
  discard checkCapabilities(mount(view), win32Capabilities(shadcnLight), strict)
echo "Transfer views: power, add-device steps, revoke, mixed delivery, history, receipt, and per-target actions passed"
