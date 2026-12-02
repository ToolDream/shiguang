import leaf
import leaf/[backend, native_theme]
import leaf/backends/win32/capabilities
import std/strutils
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
let ui = TransferUi(state: state, showDevices: true, pairKey: "must-not-render",
    onAction: proc(a: TransferAction) = action = a)
let devices = settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = ui)
doAssert find(devices, "pair-key") == nil, "no plaintext key edit in Leaf tree"
find(devices, "devices-back").handler(EventKind.click)(Event(kind: click))
doAssert action.kind == taCloseDevices

var sending = ui
sending.showDevices = false
sending.expandedFileId = "f"
for r in sending.state.outgoing.mitems: r.cancelable = true
let feed = settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = sending)
for i, id in ["old", "current"]:
  find(feed, "dest-stop-0-" & $i).handler(EventKind.click)(Event(kind: click))
  doAssert action.kind == taAskCancelDelivery and action.arg1 == id and action.arg2 == ["p", "q"][i], action.arg1

sending.pendingCancelKey = "old\0p"
let confirm = settingsView(0, false, "", true, nil, nil, activeTab = stTransfer, transfer = sending)
doAssert find(confirm, "dest-confirm-0-1") == nil
find(confirm, "dest-confirm-0-0").handler(EventKind.click)(Event(kind: click))
doAssert action.kind == taConfirmCancelDelivery and action.arg1 == "old" and action.arg2 == "p"
for view in [devices, feed, confirm]:
  discard checkCapabilities(mount(view), win32Capabilities(shadcnLight), strict)
echo "Transfer views: device form, mixed delivery, per-target stop and confirmation passed"
