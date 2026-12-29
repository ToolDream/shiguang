## Pure Nim state, grouping, and formatting model for Windows native Transfer UI.
import std/[algorithm, json, math, strutils, tables, times]

type
  PeerInfo* = object
    pin*: string
    address*: string
    mode*: string
    status*: string
    keyed*: bool

  FoundPeer* = object
    pin*: string
    address*: string

  InboxItem* = object
    id*: string
    name*: string
    size*: int64
    created*: int64
    source*: string

  DeliveryRow* = object
    fileId*: string
    id*: string
    pin*: string
    device*: string
    name*: string
    status*: string
    sent*: int64
    total*: int64
    created*: int64
    cancelable*: bool
    retryable*: bool

  OutgoingGroup* = object
    fileId*: string
    name*: string
    total*: int64
    created*: int64
    rows*: seq[DeliveryRow]

  FeedEntry* = object
    isOutgoing*: bool
    key*: string
    name*: string
    created*: int64
    inbox*: InboxItem
    outgoing*: OutgoingGroup

  TransferState* = object
    loaded*: bool
    pin*: string
    on*: bool
    stopPending*: bool
    outCount*: int
    warning*: string
    notice*: string
    addresses*: seq[string]
    peers*: seq[PeerInfo]
    found*: seq[FoundPeer]
    items*: seq[InboxItem]
    outgoing*: seq[DeliveryRow]

  ControlReply* = object
    ok*: bool
    permit*: string
    error*: string

proc strField(n: JsonNode, key: string): string =
  if n != nil and n.kind == JObject and n.hasKey(key) and n[key].kind == JString:
    return n[key].getStr()

proc boolField(n: JsonNode, key: string): bool =
  if n != nil and n.kind == JObject and n.hasKey(key) and n[key].kind == JBool:
    return n[key].getBool()

proc intField(n: JsonNode, key: string, fallback: int64 = 0): int64 =
  if n != nil and n.kind == JObject and n.hasKey(key):
    case n[key].kind
    of JInt: return n[key].getBiggestInt()
    of JFloat: return int64(n[key].getFloat())
    else: discard
  fallback

proc isHex64*(s: string): bool =
  if s.len != 64: return false
  for c in s:
    if c notin {'0'..'9', 'a'..'f'}: return false
  true

proc shortPin*(pin: string): string =
  if pin.len > 14: pin[0..7] & "…" & pin[^4..^1] else: pin

proc pinGroups*(pin: string): string =
  if not isHex64(pin): return "请填写完整的 64 位小写十六进制指纹"
  var parts: seq[string]
  for i in countup(0, 56, 8):
    parts.add(pin[i ..< i + 8])
  parts.join(" ")

proc formatBytes*(n: int64): string =
  if n < 0: return "未知大小"
  if n < 1024: return $n & " B"
  const units = ["KiB", "MiB", "GiB", "TiB"]
  var v = float64(n) / 1024.0
  var idx = 0
  while v >= 1024.0 and idx < units.high:
    v /= 1024.0
    inc idx
  let numStr =
    if v >= 100.0: $int(round(v))
    else:
      let tenths = int(round(v * 10.0))
      if tenths mod 10 == 0: $(tenths div 10)
      else: $(tenths div 10) & "." & $(tenths mod 10)
  numStr & " " & units[idx]

proc progressText*(sent, total: int64): string =
  if total >= 0: formatBytes(max(0'i64, sent)) & " / " & formatBytes(total)
  else: "已发送 " & formatBytes(max(0'i64, sent))

proc progressPercent*(sent, total: int64): int =
  if total <= 0: return -1
  let clamped = max(0'i64, min(sent, total))
  if clamped == total: return 100
  min(99, int(100.0 * float64(clamped) / float64(total)))

proc formatClock*(unixSeconds: int64): string =
  if unixSeconds <= 0 or unixSeconds >= 253402214400'i64: return ""
  fromUnix(unixSeconds).local.format("HH:mm")

proc transferDay*(unixSeconds: int64, today: DateTime): string =
  if unixSeconds <= 0 or unixSeconds >= 253402214400'i64: return "日期未知"
  let day = fromUnix(unixSeconds).local.format("yyyy-MM-dd")
  if day == today.format("yyyy-MM-dd"): "今天"
  elif day == (today - 1.days).format("yyyy-MM-dd"): "昨天"
  else: day

proc modeLabel*(mode: string): string =
  case mode
  of "lan": "同一局域网"
  of "direct": "公网直连"
  of "relay": "自建中继"
  else: mode

proc parseTransferState*(raw: string): TransferState =
  if raw.len == 0: return
  try:
    let root = parseJson(raw)
    if root.kind != JObject: return
    result.loaded = true
    result.pin = strField(root, "Pin")
    result.on = boolField(root, "On")
    result.stopPending = boolField(root, "StopPending")
    result.outCount = int(intField(root, "Out", 0))
    result.warning = strField(root, "Warning")
    result.notice = strField(root, "Notice")
    if root.hasKey("Addresses") and root["Addresses"].kind == JArray:
      for a in root["Addresses"]:
        if a.kind == JString and a.getStr().len > 0:
          result.addresses.add(a.getStr())
    if root.hasKey("Peers") and root["Peers"].kind == JArray:
      for p in root["Peers"]:
        let pin = strField(p, "Pin")
        if pin.len == 0: continue
        result.peers.add(PeerInfo(
          pin: pin,
          address: strField(p, "Address"),
          mode: strField(p, "Mode"),
          status: strField(p, "Status"),
          keyed: boolField(p, "Keyed")))
    if root.hasKey("Found") and root["Found"].kind == JArray:
      for f in root["Found"]:
        let pin = strField(f, "Pin")
        let addrStr = strField(f, "Address")
        if pin.len > 0 and addrStr.len > 0:
          result.found.add(FoundPeer(pin: pin, address: addrStr))
    if root.hasKey("Items") and root["Items"].kind == JArray:
      for it in root["Items"]:
        let id = strField(it, "ID")
        if id.len == 0: continue
        let name = strField(it, "Name")
        result.items.add(InboxItem(
          id: id,
          name: (if name.len > 0: name else: "未命名文件"),
          size: intField(it, "Size", -1),
          created: max(0'i64, intField(it, "Created", 0)),
          source: strField(it, "From")))
    if root.hasKey("Outgoing") and root["Outgoing"].kind == JArray:
      for r in root["Outgoing"]:
        let id = strField(r, "ID")
        let fid = strField(r, "FileID")
        let pin = strField(r, "Pin")
        if id.len == 0 and fid.len == 0 and pin.len == 0: continue
        let name = strField(r, "Name")
        result.outgoing.add(DeliveryRow(
          fileId: (if fid.len > 0: fid else: id),
          id: id,
          pin: pin,
          device: strField(r, "Device"),
          name: (if name.len > 0: name else: "未命名文件"),
          status: strField(r, "Status"),
          sent: max(0'i64, intField(r, "Sent", 0)),
          total: intField(r, "Total", -1),
          created: max(0'i64, intField(r, "Created", 0)),
          cancelable: boolField(r, "Cancelable"),
          retryable: boolField(r, "Retryable")))
  except CatchableError:
    result = TransferState()

proc parseControlReply*(raw: string): ControlReply =
  if raw.len == 0:
    return ControlReply(ok: false, error: "操作未返回结果")
  try:
    let root = parseJson(raw)
    result.ok = boolField(root, "ok")
    result.permit = strField(root, "permit")
    result.error = strField(root, "error")
  except CatchableError:
    result = ControlReply(ok: false, error: "响应解析失败")

proc resolveDevice*(device, pin: string, peerAddr: Table[string, string]): string =
  let d = device.strip()
  if d.len > 0: return d
  if pin.len > 0 and peerAddr.hasKey(pin) and peerAddr[pin].len > 0:
    return peerAddr[pin]
  if pin.len > 0: return "指纹 " & shortPin(pin)
  "已批准设备"

proc senderLabel*(item: InboxItem, peers: seq[PeerInfo]): string =
  if not isHex64(item.source): return "来源未知"
  for peer in peers:
    if peer.pin == item.source and peer.address.len > 0: return peer.address
  "指纹 " & shortPin(item.source)

proc groupOutgoing*(rows: seq[DeliveryRow], peers: seq[PeerInfo]): seq[OutgoingGroup] =
  var peerAddr = initTable[string, string]()
  for p in peers:
    if p.pin.len > 0 and p.address.len > 0:
      peerAddr[p.pin] = p.address
  var idxByGroup = initTable[string, int]()
  var seen = initTable[string, bool]()
  for raw in rows:
    let dedup = raw.id & "\0" & raw.pin
    if seen.hasKey(dedup): continue
    seen[dedup] = true
    var norm = raw
    if norm.fileId.len == 0: norm.fileId = norm.id
    norm.device = resolveDevice(norm.device, norm.pin, peerAddr)
    if idxByGroup.hasKey(norm.fileId):
      let gi = idxByGroup[norm.fileId]
      result[gi].rows.add(norm)
      if result[gi].total < 0 and norm.total >= 0: result[gi].total = norm.total
      if norm.created > result[gi].created: result[gi].created = norm.created
    else:
      idxByGroup[norm.fileId] = result.len
      result.add(OutgoingGroup(
        fileId: norm.fileId,
        name: norm.name,
        total: norm.total,
        created: norm.created,
        rows: @[norm]))

proc buildFeed*(state: TransferState): seq[FeedEntry] =
  for g in groupOutgoing(state.outgoing, state.peers):
    result.add(FeedEntry(isOutgoing: true, key: "out:" & g.fileId,
      name: g.name, created: g.created, outgoing: g))
  for it in state.items:
    result.add(FeedEntry(isOutgoing: false, key: "in:" & it.id,
      name: it.name, created: it.created, inbox: it))
  result.sort(proc(a, b: FeedEntry): int =
    if a.created != b.created: return cmp(b.created, a.created)
    if a.isOutgoing != b.isOutgoing: return (if a.isOutgoing: -1 else: 1)
    result = cmp(a.name, b.name)
    if result == 0: result = cmp(a.key, b.key))

proc connectionFact*(state: TransferState): string =
  if not state.loaded: return "共享状态不可用"
  if state.stopPending: return "网络已停止 · 关闭尚未保存"
  if not state.on: return "共享未开启"
  for r in state.outgoing:
    if r.status == "sending": return "共享已开启 · 正在传输"
  if state.peers.len == 0: return "共享已开启 · 暂未添加设备"
  "共享已开启 · " & $state.peers.len & " 台已批准设备"

proc inboxSubtitle*(item: InboxItem): string =
  var parts = @["已接收"]
  if item.size >= 0: parts.add(formatBytes(item.size))
  let c = formatClock(item.created)
  if c.len > 0: parts.add(c)
  parts.join(" · ")

proc outgoingSubtitle*(group: OutgoingGroup): string =
  if group.rows.len == 0: return ""
  let target = if group.rows.len == 1: group.rows[0].device else: $group.rows.len & " 台设备"
  for r in group.rows:
    if r.status == "sending": return "发送中 · " & progressText(r.sent, r.total)
  for r in group.rows:
    if r.status == "confirming": return "等待对方确认 · " & progressText(r.sent, r.total)
  var counts = initOrderedTable[string, int]()
  for r in group.rows: counts.mgetOrPut(r.status, 0).inc
  var parts: seq[string]
  for status, n in counts:
    let label = case status
      of "received": (if counts.len == 1: "对方已确认收到" else: "已收到")
      of "cancelled": "已停止"
      of "paused": "已暂停"
      of "waiting": "等待上线"
      of "unavailable": "源文件不可用"
      of "error": "发送失败"
      else: "等待处理"
    if counts.len == 1: return "发往 " & target & " · " & label
    parts.add($n & " 台" & label)
  parts.join(" · ")


proc activeProgressRow*(group: OutgoingGroup): tuple[hasRow: bool, row: DeliveryRow] =
  for r in group.rows:
    if r.status == "sending": return (true, r)
  for r in group.rows:
    if r.status == "confirming": return (true, r)
  (false, DeliveryRow())

proc historyStatus*(group: OutgoingGroup, sharing: bool): string =
  let active = activeProgressRow(group)
  if active.hasRow and sharing:
    if active.row.status == "confirming": return "待对方确认"
    let pct = progressPercent(active.row.sent, active.row.total)
    return if pct >= 0: "发送中 " & $pct & "%" else: "发送中"
  var labels: seq[string]
  for target in group.rows:
    let label = case target.status
      of "received": "已送达"
      of "cancelled": "已停止"
      of "paused": "已暂停"
      of "error": "发送失败"
      of "unavailable": "源文件不可用"
      of "confirming": "待对方确认"
      else: (if sharing: "等待上线" else: "共享已关闭")
    if label notin labels: labels.add(label)
  if labels.len == 0: ""
  elif labels.len == 1: labels[0]
  elif "已送达" in labels: "部分送达"
  elif "发送失败" in labels: "部分失败"
  elif "源文件不可用" in labels: "源文件不可用"
  elif "已暂停" in labels: "部分暂停"
  elif "已停止" in labels: "部分停止"
  else: "等待投递"

proc rowDetail*(row: DeliveryRow): string =
  case row.status
  of "sending": progressText(row.sent, row.total)
  of "confirming": progressText(row.sent, row.total) & " · 未获收件确认"
  of "received":
    if row.total >= 0: "对方已确认收到 · " & formatBytes(row.total)
    else: "对方已确认收到"
  of "cancelled": "已停止发送"
  of "paused": "已暂停 · 继续时从头发送"
  of "unavailable": "源文件不可用"
  of "error":
    if row.sent > 0: "发送失败 · 已传 " & formatBytes(row.sent)
    else: "发送失败"
  else:
    if row.total >= 0: "等待上线 · " & formatBytes(row.total)
    else: "等待上线"

proc simpleActionJson*(action: string): string =
  $(%*{"Action": action})

proc cancelDeliveryJson*(itemId, pin: string): string =
  $(%*{"Action": "cancelDelivery", "ItemID": itemId, "Peer": {"Pin": pin}})

proc pauseDeliveryJson*(itemId, pin: string; pause: bool): string =
  $(%*{"Action": (if pause: "pauseDelivery" else: "resumeDelivery"),
    "ItemID": itemId, "Peer": {"Pin": pin}})

proc retryDeliveryJson*(itemId, pin: string): string =
  $(%*{"Action": "retryDelivery", "ItemID": itemId, "Peer": {"Pin": pin}})

proc revokeJson*(pin: string): string =
  $(%*{"Action": "revoke", "Peer": {"Pin": pin}})

proc permitJson*(key: string): string =
  $(%*{"Action": "permit", "Peer": {"Key": key}})

proc approveJson*(pin, address, mode, key: string): string =
  $(%*{"Action": "approve", "Peer": {"Pin": pin, "Address": address, "Mode": mode, "Key": key}})
