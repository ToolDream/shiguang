import Foundation
import Security
import ImageIO

struct PeerInfo: Codable, Equatable {
    let Pin: String
    let Address: String
    let Mode: String
    let Status: String
    let Keyed: Bool
}

struct FoundPeer: Codable, Equatable {
    let Pin: String
    let Address: String
}

struct InboxItem: Codable, Equatable {
    let ID: String
    let Name: String
    let Size: Int64
    let Created: Int64?
}

struct DeliveryRow: Codable, Equatable {
    let FileID: String?
    let ID: String
    let Pin: String
    let Device: String
    let Name: String
    let Status: String
    let Sent: Int64
    let Total: Int64
    let Created: Int64?
    let Cancelable: Bool
}

struct TransferState: Codable, Equatable {
    let Pin: String
    let On: Bool
    let StopPending: Bool
    let Out: Int
    let Warning: String
    let Notice: String
    let Addresses: [String]?
    let Peers: [PeerInfo]?
    let Found: [FoundPeer]?
    let Items: [InboxItem]?
    let Outgoing: [DeliveryRow]?

    var addressesList: [String] { Addresses ?? [] }
    var peersList: [PeerInfo] { Peers ?? [] }
    var foundList: [FoundPeer] { Found ?? [] }
    var itemsList: [InboxItem] { Items ?? [] }
    var outgoingList: [DeliveryRow] { Outgoing ?? [] }
}

struct ControlReply: Codable, Equatable {
    let ok: Bool
    let permit: String?
    let error: String?
}

struct OutgoingGroup: Equatable {
    let fileID: String
    let name: String
    let total: Int64
    let created: Int64
    let rows: [DeliveryRow]
}

enum FeedEntry: Equatable {
    case outgoing(OutgoingGroup)
    case inbox(InboxItem)

    var key: String {
        switch self {
        case .outgoing(let g): return "out:" + g.fileID
        case .inbox(let i): return "in:" + i.ID
        }
    }

    var name: String {
        switch self {
        case .outgoing(let g): return g.name
        case .inbox(let i): return i.Name
        }
    }

    var created: Int64 {
        switch self {
        case .outgoing(let g): return g.created
        case .inbox(let i): return max(0, i.Created ?? 0)
        }
    }

    var isOutgoing: Bool {
        if case .outgoing = self { return true }
        return false
    }
}

enum TransferModel {
    static func parseState(_ raw: String) -> TransferState? {
        guard let data = raw.data(using: .utf8) else { return nil }
        return try? JSONDecoder().decode(TransferState.self, from: data)
    }

    static func parseControlReply(_ raw: String?) -> ControlReply {
        guard let raw = raw, let data = raw.data(using: .utf8),
              let reply = try? JSONDecoder().decode(ControlReply.self, from: data) else {
            return ControlReply(ok: false, permit: nil, error: "操作未返回有效结果")
        }
        return reply
    }

    static func groupOutgoing(_ rows: [DeliveryRow], peers: [PeerInfo]) -> [OutgoingGroup] {
        var peerAddr: [String: String] = [:]
        for p in peers where !p.Pin.isEmpty && !p.Address.isEmpty {
            peerAddr[p.Pin] = p.Address
        }
        var order: [String] = []
        var grouped: [String: [DeliveryRow]] = [:]
        var names: [String: String] = [:]
        var totals: [String: Int64] = [:]
        var createdMap: [String: Int64] = [:]
        var seen: Set<String> = []

        for r in rows {
            let dedup = r.ID + "\0" + r.Pin
            guard seen.insert(dedup).inserted else { continue }
            let gid = (r.FileID?.isEmpty == false) ? r.FileID! : r.ID
            let dev = resolveDevice(r.Device, pin: r.Pin, peerAddr: peerAddr)
            let created = max(0, r.Created ?? 0)
            let norm = DeliveryRow(
                FileID: gid,
                ID: r.ID,
                Pin: r.Pin,
                Device: dev,
                Name: r.Name.isEmpty ? "未命名文件" : r.Name,
                Status: r.Status,
                Sent: max(0, r.Sent),
                Total: r.Total,
                Created: created,
                Cancelable: r.Cancelable
            )
            if grouped[gid] == nil {
                order.append(gid)
                grouped[gid] = [norm]
                names[gid] = norm.Name
                totals[gid] = norm.Total
                createdMap[gid] = created
            } else {
                grouped[gid]?.append(norm)
                if (totals[gid] ?? -1) < 0 && norm.Total >= 0 {
                    totals[gid] = norm.Total
                }
                if created > (createdMap[gid] ?? 0) {
                    createdMap[gid] = created
                }
            }
        }
        return order.map { gid in
            OutgoingGroup(
                fileID: gid,
                name: names[gid] ?? "未命名文件",
                total: totals[gid] ?? -1,
                created: createdMap[gid] ?? 0,
                rows: grouped[gid] ?? []
            )
        }
    }

    static func buildFeed(_ state: TransferState) -> [FeedEntry] {
        var entries: [FeedEntry] = groupOutgoing(state.outgoingList, peers: state.peersList).map { .outgoing($0) }
        entries.append(contentsOf: state.itemsList.map { .inbox($0) })
        entries.sort { a, b in
            if a.created != b.created { return a.created > b.created }
            if a.isOutgoing != b.isOutgoing { return a.isOutgoing }
            return a.name < b.name
        }
        return entries
    }

    static func resolveDevice(_ device: String, pin: String, peerAddr: [String: String]) -> String {
        let trimmed = device.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmed.isEmpty { return trimmed }
        if let addr = peerAddr[pin], !addr.isEmpty { return addr }
        if !pin.isEmpty { return "指纹 " + shortPin(pin) }
        return "已批准设备"
    }

    static func connectionFact(_ state: TransferState) -> String {
        if state.StopPending { return "网络已停止 · 关闭尚未保存" }
        if !state.On { return "共享未开启" }
        if state.outgoingList.contains(where: { $0.Status == "sending" }) {
            return "共享已开启 · 正在传输"
        }
        let n = state.peersList.count
        if n == 0 { return "共享已开启 · 暂未添加设备" }
        return "共享已开启 · \(n) 台已批准设备"
    }

    static func inboxSubtitle(_ item: InboxItem) -> String {
        var parts = ["已接收"]
        if item.Size >= 0 { parts.append(formatBytes(item.Size)) }
        let clock = formatClock(item.Created ?? 0)
        if !clock.isEmpty { parts.append(clock) }
        return parts.joined(separator: " · ")
    }

    static func outgoingSubtitle(_ group: OutgoingGroup) -> String {
        guard !group.rows.isEmpty else { return "" }
        let target = group.rows.count == 1 ? group.rows[0].Device : "\(group.rows.count) 台设备"
        if let active = group.rows.first(where: { $0.Status == "sending" }) {
            return "发送中 · " + progressText(sent: active.Sent, total: active.Total)
        }
        if let confirming = group.rows.first(where: { $0.Status == "confirming" }) {
            return "等待对方确认 · " + progressText(sent: confirming.Sent, total: confirming.Total)
        }
        let counts = Dictionary(grouping: group.rows, by: { $0.Status })
        if counts.count == 1 { return "发往 \(target) · " + statusLabel(group.rows[0].Status) }
        return counts.keys.sorted().map { status in
            let label = status == "received" ? "已收到" : statusLabel(status)
            return "\(counts[status]?.count ?? 0) 台" + label
        }.joined(separator: " · ")
    }

    static func activeProgressRow(_ group: OutgoingGroup) -> DeliveryRow? {
        group.rows.first(where: { $0.Status == "sending" })
            ?? group.rows.first(where: { $0.Status == "confirming" })
    }

    static func statusLabel(_ status: String) -> String {
        switch status {
        case "waiting": return "等待上线"
        case "sending": return "发送中"
        case "confirming": return "等待对方确认"
        case "received": return "对方已确认收到"
        case "cancelled": return "已停止"
        case "unavailable": return "源文件不可用"
        case "error": return "发送失败"
        default: return status.isEmpty ? "等待处理" : status
        }
    }

    static func rowDetail(_ row: DeliveryRow) -> String {
        switch row.Status {
        case "sending":
            return progressText(sent: row.Sent, total: row.Total)
        case "confirming":
            return progressText(sent: row.Sent, total: row.Total) + " · 未获收件确认"
        case "received":
            return row.Total >= 0 ? "对方已确认收到 · \(formatBytes(row.Total))" : "对方已确认收到"
        case "cancelled":
            return "已停止发送"
        case "unavailable":
            return "源文件不可用"
        case "error":
            return row.Sent > 0 ? "发送失败 · 已传 \(formatBytes(row.Sent))" : "发送失败"
        default:
            return row.Total >= 0 ? "等待上线 · \(formatBytes(row.Total))" : "等待上线"
        }
    }

    static func progressText(sent: Int64, total: Int64) -> String {
        if total >= 0 {
            return "\(formatBytes(max(0, sent))) / \(formatBytes(total))"
        }
        return "已发送 \(formatBytes(max(0, sent)))"
    }

    static func progressFraction(sent: Int64, total: Int64) -> Double? {
        guard total > 0 else { return nil }
        let clamped = Double(max(0, min(sent, total)))
        return clamped / Double(total)
    }

    static func formatBytes(_ n: Int64) -> String {
        if n < 0 { return "未知大小" }
        if n < 1024 { return "\(n) B" }
        let units = ["KiB", "MiB", "GiB", "TiB"]
        var v = Double(n) / 1024.0
        var i = 0
        while v >= 1024.0 && i < units.count - 1 {
            v /= 1024.0
            i += 1
        }
        let s: String
        if v >= 100.0 {
            s = String(format: "%.0f", v)
        } else {
            let raw = String(format: "%.1f", v)
            s = raw.hasSuffix(".0") ? String(raw.dropLast(2)) : raw
        }
        return "\(s) \(units[i])"
    }

    static func shortPin(_ pin: String) -> String {
        guard pin.count > 14 else { return pin }
        return "\(pin.prefix(8))…\(pin.suffix(4))"
    }

    static func isHex64(_ s: String) -> Bool {
        guard s.count == 64 else { return false }
        return s.unicodeScalars.allSatisfy {
            ($0.value >= 48 && $0.value <= 57) || ($0.value >= 97 && $0.value <= 102)
        }
    }

    static func pinGroups(_ pin: String) -> String {
        guard isHex64(pin) else { return "请填写完整的 64 位小写十六进制指纹" }
        var chunks: [Substring] = []
        var idx = pin.startIndex
        while idx < pin.endIndex {
            let next = pin.index(idx, offsetBy: 8)
            chunks.append(pin[idx..<next])
            idx = next
        }
        return chunks.joined(separator: " ")
    }

    static func formatClock(_ unixSeconds: Int64) -> String {
        guard unixSeconds > 0 else { return "" }
        let fmt = DateFormatter()
        fmt.locale = Locale(identifier: "en_US_POSIX")
        fmt.dateFormat = "HH:mm"
        return fmt.string(from: Date(timeIntervalSince1970: TimeInterval(unixSeconds)))
    }

    static func formatDateGroup(_ unixSeconds: Int64, now: Date = Date()) -> String {
        guard unixSeconds > 0 else { return "" }
        let date = Date(timeIntervalSince1970: TimeInterval(unixSeconds))
        let cal = Calendar.current
        if cal.isDate(date, inSameDayAs: now) { return "今天" }
        if let yesterday = cal.date(byAdding: .day, value: -1, to: now),
           cal.isDate(date, inSameDayAs: yesterday) { return "昨天" }
        let fmt = DateFormatter()
        fmt.locale = Locale(identifier: "en_US_POSIX")
        fmt.dateFormat = "yyyy-MM-dd"
        return fmt.string(from: date)
    }

    static func fileCategory(_ name: String) -> String {
        let ext = (name as NSString).pathExtension.lowercased()
        switch ext {
        case "png", "jpg", "jpeg", "webp", "gif", "bmp", "heic", "heif": return "image"
        case "mp4", "mov", "mkv", "webm", "avi", "m4v": return "video"
        case "pdf", "txt", "md", "doc", "docx", "xls", "xlsx", "ppt", "pptx": return "doc"
        default: return "file"
        }
    }

    static func modeLabel(_ mode: String) -> String {
        switch mode {
        case "lan": return "同一局域网"
        case "direct": return "公网直连"
        case "relay": return "自建中继"
        default: return mode
        }
    }

    static func generateHexKey() -> String? {
        var bytes = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes) == errSecSuccess else { return nil }
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    static func encodeJSON(_ obj: [String: Any]) -> String? {
        guard let data = try? JSONSerialization.data(withJSONObject: obj, options: []),
              let text = String(data: data, encoding: .utf8) else { return nil }
        return text
    }

    static func simpleActionJSON(_ action: String) -> String {
        encodeJSON(["Action": action]) ?? "{}"
    }

    static func cancelDeliveryJSON(itemID: String, pin: String) -> String {
        encodeJSON(["Action": "cancelDelivery", "ItemID": itemID, "Peer": ["Pin": pin]]) ?? "{}"
    }

    static func revokeJSON(pin: String) -> String {
        encodeJSON(["Action": "revoke", "Peer": ["Pin": pin]]) ?? "{}"
    }

    static func permitJSON(key: String) -> String {
        encodeJSON(["Action": "permit", "Peer": ["Key": key]]) ?? "{}"
    }

    static func approveJSON(pin: String, address: String, mode: String, key: String) -> String {
        encodeJSON([
            "Action": "approve",
            "Peer": ["Pin": pin, "Address": address, "Mode": mode, "Key": key]
        ]) ?? "{}"
    }
}

enum TransferBridge {
    private static let previews = DispatchQueue(label: "拾光收件缩略图")
    private static let cache: NSCache<NSString, CGImage> = {
        let cache = NSCache<NSString, CGImage>()
        cache.totalCostLimit = 2 * 1024 * 1024
        return cache
    }()

    static func thumbnail(_ entry: FeedEntry, show: @escaping (CGImage) -> Void) {
        guard case .inbox(let item) = entry, TransferModel.fileCategory(item.Name) == "image",
              (1...32*1024*1024).contains(item.Size) else { return }
        previews.async {
            let key = item.ID as NSString
            if let image = cache.object(forKey: key) { DispatchQueue.main.async { show(image) }; return }
            guard let path = item.ID.withCString({ SGExport($0) }) else { return }
            defer { SGFree(path) }
            let url = URL(fileURLWithPath: String(cString: path))
            guard let size = try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize,
                  size > 0, size <= 32*1024*1024,
                  let src = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
                  let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
                  let w = props[kCGImagePropertyPixelWidth] as? Int, let h = props[kCGImagePropertyPixelHeight] as? Int,
                  (1...32768).contains(w), (1...32768).contains(h), w*h <= 64000000,
                  let image = CGImageSourceCreateThumbnailAtIndex(src, 0, [
                    kCGImageSourceCreateThumbnailFromImageAlways: true,
                    kCGImageSourceCreateThumbnailWithTransform: true,
                    kCGImageSourceThumbnailMaxPixelSize: 192] as CFDictionary) else { return }
            cache.setObject(image, forKey: key, cost: image.bytesPerRow * image.height)
            DispatchQueue.main.async { show(image) }
        }
    }

    static func readState() -> TransferState? {
        guard let ptr = SGState() else { return nil }
        defer { SGFree(ptr) }
        return TransferModel.parseState(String(cString: ptr))
    }

    static func sendControl(_ json: String) -> ControlReply {
        let replyStr: String? = json.withCString { cstr in
            guard let ptr = SGControl(cstr) else { return nil }
            defer { SGFree(ptr) }
            return String(cString: ptr)
        }
        return TransferModel.parseControlReply(replyStr)
    }
}
