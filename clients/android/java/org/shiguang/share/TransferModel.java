package org.shiguang.share;

import java.text.SimpleDateFormat;
import java.util.*;

/**
 * Pure Java state/model layer for Shiguang native Android transfer UI.
 * No Android runtime dependencies so unit tests run directly on a standard JVM.
 */
public final class TransferModel {
    private TransferModel() {}

    public static final class PeerInfo {
        public final String pin;
        public final String address;
        public final String mode;
        public final String status;
        public final boolean keyed;

        public PeerInfo(String pin, String address, String mode, String status, boolean keyed) {
            this.pin = pin;
            this.address = address;
            this.mode = mode;
            this.status = status;
            this.keyed = keyed;
        }
    }

    public static final class FoundPeer {
        public final String pin;
        public final String address;

        public FoundPeer(String pin, String address) {
            this.pin = pin;
            this.address = address;
        }
    }

    public static final class InboxItem {
        public final String id;
        public final String name;
        public final long size;
        public final long created;

        public InboxItem(String id, String name, long size, long created) {
            this.id = id;
            this.name = name;
            this.size = size;
            this.created = created;
        }
    }

    public static final class DeliveryRow {
        public final String fileId;
        public final String id;
        public final String pin;
        public final String device;
        public final String name;
        public final String status;
        public final long sent;
        public final long total;
        public final long created;
        public final boolean cancelable;

        public DeliveryRow(String fileId, String id, String pin, String device, String name,
                           String status, long sent, long total, long created, boolean cancelable) {
            this.fileId = fileId;
            this.id = id;
            this.pin = pin;
            this.device = device;
            this.name = name;
            this.status = status;
            this.sent = sent;
            this.total = total;
            this.created = created;
            this.cancelable = cancelable;
        }
    }

    public static final class OutgoingGroup {
        public final String fileId;
        public final String name;
        public final long total;
        public final long created;
        public final List<DeliveryRow> rows;

        public OutgoingGroup(String fileId, String name, long total, long created, List<DeliveryRow> rows) {
            this.fileId = fileId;
            this.name = name;
            this.total = total;
            this.created = created;
            this.rows = rows;
        }
    }

    public static final class FeedEntry {
        public final boolean isOutgoing;
        public final String key;
        public final String name;
        public final long created;
        public final InboxItem inbox;
        public final OutgoingGroup outgoing;

        private FeedEntry(boolean isOutgoing, String key, String name, long created,
                          InboxItem inbox, OutgoingGroup outgoing) {
            this.isOutgoing = isOutgoing;
            this.key = key;
            this.name = name;
            this.created = created;
            this.inbox = inbox;
            this.outgoing = outgoing;
        }

        public static FeedEntry ofInbox(InboxItem item) {
            return new FeedEntry(false, "in:" + item.id, item.name, item.created, item, null);
        }

        public static FeedEntry ofOutgoing(OutgoingGroup group) {
            return new FeedEntry(true, "out:" + group.fileId, group.name, group.created, null, group);
        }
    }

    public static final class State {
        public final String pin;
        public final boolean on;
        public final boolean stopPending;
        public final int outCount;
        public final String warning;
        public final String notice;
        public final List<String> addresses;
        public final List<PeerInfo> peers;
        public final List<FoundPeer> found;
        public final List<InboxItem> items;
        public final List<DeliveryRow> outgoing;

        public State(String pin, boolean on, boolean stopPending, int outCount,
                     String warning, String notice, List<String> addresses,
                     List<PeerInfo> peers, List<FoundPeer> found,
                     List<InboxItem> items, List<DeliveryRow> outgoing) {
            this.pin = pin;
            this.on = on;
            this.stopPending = stopPending;
            this.outCount = outCount;
            this.warning = warning;
            this.notice = notice;
            this.addresses = addresses;
            this.peers = peers;
            this.found = found;
            this.items = items;
            this.outgoing = outgoing;
        }
    }

    public static final class ControlReply {
        public final boolean ok;
        public final String permit;
        public final String error;

        public ControlReply(boolean ok, String permit, String error) {
            this.ok = ok;
            this.permit = permit;
            this.error = error;
        }
    }

    public static State parseState(String raw) {
        Map<String, Object> m = asObject(parseJson(raw));
        String pin = str(m.get("Pin"));
        boolean on = bool(m.get("On"));
        boolean stopPending = bool(m.get("StopPending"));
        int outCount = (int) num(m.get("Out"), 0);
        String warning = str(m.get("Warning"));
        String notice = str(m.get("Notice"));

        List<String> addresses = new ArrayList<>();
        for (Object o : asList(m.get("Addresses"))) {
            String s = str(o);
            if (!s.isEmpty()) addresses.add(s);
        }

        List<PeerInfo> peers = new ArrayList<>();
        for (Object o : asList(m.get("Peers"))) {
            Map<String, Object> p = asObject(o);
            String pPin = str(p.get("Pin"));
            if (pPin.isEmpty()) continue;
            peers.add(new PeerInfo(pPin, str(p.get("Address")), str(p.get("Mode")),
                str(p.get("Status")), bool(p.get("Keyed"))));
        }

        List<FoundPeer> found = new ArrayList<>();
        for (Object o : asList(m.get("Found"))) {
            Map<String, Object> f = asObject(o);
            String fPin = str(f.get("Pin"));
            String fAddr = str(f.get("Address"));
            if (!fPin.isEmpty() && !fAddr.isEmpty()) {
                found.add(new FoundPeer(fPin, fAddr));
            }
        }

        List<InboxItem> items = new ArrayList<>();
        for (Object o : asList(m.get("Items"))) {
            Map<String, Object> it = asObject(o);
            String id = str(it.get("ID"));
            String name = str(it.get("Name"));
            if (id.isEmpty()) continue;
            items.add(new InboxItem(id, name.isEmpty() ? "未命名文件" : name,
                num(it.get("Size"), -1), num(it.get("Created"), 0)));
        }

        List<DeliveryRow> outgoing = new ArrayList<>();
        for (Object o : asList(m.get("Outgoing"))) {
            Map<String, Object> r = asObject(o);
            String id = str(r.get("ID"));
            String fileId = str(r.get("FileID"));
            String rPin = str(r.get("Pin"));
            if (id.isEmpty() && fileId.isEmpty() && rPin.isEmpty()) continue;
            String name = str(r.get("Name"));
            outgoing.add(new DeliveryRow(
                fileId.isEmpty() ? id : fileId,
                id,
                rPin,
                str(r.get("Device")),
                name.isEmpty() ? "未命名文件" : name,
                str(r.get("Status")),
                Math.max(0L, num(r.get("Sent"), 0)),
                num(r.get("Total"), -1),
                Math.max(0L, num(r.get("Created"), 0)),
                bool(r.get("Cancelable"))
            ));
        }

        return new State(pin, on, stopPending, outCount, warning, notice,
            addresses, peers, found, items, outgoing);
    }

    public static ControlReply parseControlReply(String raw) {
        if (raw == null || raw.trim().isEmpty()) {
            return new ControlReply(false, "", "操作未返回结果");
        }
        Map<String, Object> m = asObject(parseJson(raw));
        return new ControlReply(bool(m.get("ok")), str(m.get("permit")), str(m.get("error")));
    }

    public static List<OutgoingGroup> groupOutgoing(List<DeliveryRow> rows, List<PeerInfo> peers) {
        Map<String, String> peerAddr = new HashMap<>();
        if (peers != null) {
            for (PeerInfo p : peers) {
                if (p != null && !p.pin.isEmpty() && !p.address.isEmpty()) {
                    peerAddr.put(p.pin, p.address);
                }
            }
        }
        Map<String, List<DeliveryRow>> byGroup = new LinkedHashMap<>();
        Map<String, String> groupNames = new HashMap<>();
        Map<String, Long> groupTotals = new HashMap<>();
        Map<String, Long> groupCreated = new HashMap<>();
        Set<String> seenKeys = new HashSet<>();

        if (rows != null) {
            for (DeliveryRow raw : rows) {
                if (raw == null) continue;
                String dedupKey = raw.id + "\0" + raw.pin;
                if (!seenKeys.add(dedupKey)) continue;
                String dev = resolveDevice(raw.device, raw.pin, peerAddr);
                DeliveryRow norm = new DeliveryRow(
                    raw.fileId, raw.id, raw.pin, dev, raw.name, raw.status,
                    raw.sent, raw.total, raw.created, raw.cancelable
                );
                String gid = norm.fileId;
                List<DeliveryRow> list = byGroup.get(gid);
                if (list == null) {
                    list = new ArrayList<>();
                    byGroup.put(gid, list);
                    groupNames.put(gid, norm.name);
                    groupTotals.put(gid, norm.total);
                    groupCreated.put(gid, norm.created);
                } else {
                    if (groupTotals.get(gid) < 0 && norm.total >= 0) {
                        groupTotals.put(gid, norm.total);
                    }
                    if (norm.created > groupCreated.get(gid)) {
                        groupCreated.put(gid, norm.created);
                    }
                }
                list.add(norm);
            }
        }

        List<OutgoingGroup> groups = new ArrayList<>(byGroup.size());
        for (Map.Entry<String, List<DeliveryRow>> e : byGroup.entrySet()) {
            String gid = e.getKey();
            groups.add(new OutgoingGroup(gid, groupNames.get(gid),
                groupTotals.get(gid), groupCreated.get(gid), e.getValue()));
        }
        return groups;
    }

    public static List<FeedEntry> buildFeed(State state) {
        List<FeedEntry> entries = new ArrayList<>();
        if (state == null) return entries;
        for (OutgoingGroup g : groupOutgoing(state.outgoing, state.peers)) {
            entries.add(FeedEntry.ofOutgoing(g));
        }
        for (InboxItem item : state.items) {
            entries.add(FeedEntry.ofInbox(item));
        }
        Collections.sort(entries, new Comparator<FeedEntry>() {
            @Override
            public int compare(FeedEntry a, FeedEntry b) {
                if (a.created != b.created) {
                    return Long.compare(b.created, a.created);
                }
                if (a.isOutgoing != b.isOutgoing) {
                    return a.isOutgoing ? -1 : 1;
                }
                return a.name.compareTo(b.name);
            }
        });
        return entries;
    }

    public static String resolveDevice(String device, String pin, Map<String, String> peerAddr) {
        if (device != null && !device.trim().isEmpty()) return device.trim();
        if (pin != null && peerAddr != null) {
            String addr = peerAddr.get(pin);
            if (addr != null && !addr.trim().isEmpty()) return addr.trim();
        }
        if (pin != null && !pin.isEmpty()) return "指纹 " + shortPin(pin);
        return "已批准设备";
    }

    public static String connectionFact(State state) {
        if (state == null) return "正在读取共享状态";
        if (state.stopPending) return "网络已停止 · 关闭尚未保存";
        if (!state.on) return "共享未开启";
        boolean sending = false;
        for (DeliveryRow r : state.outgoing) {
            if ("sending".equals(r.status)) {
                sending = true;
                break;
            }
        }
        if (sending) {
            return "共享已开启 · 正在传输";
        }
        int n = state.peers.size();
        if (n == 0) return "共享已开启 · 暂未添加设备";
        return "共享已开启 · " + n + " 台已批准设备";
    }

    public static String inboxSubtitle(InboxItem item) {
        if (item == null) return "已接收";
        StringBuilder sb = new StringBuilder("已接收");
        if (item.size >= 0) {
            sb.append(" · ").append(formatBytes(item.size));
        }
        String clock = formatClock(item.created);
        if (!clock.isEmpty()) {
            sb.append(" · ").append(clock);
        }
        return sb.toString();
    }

    public static String outgoingSubtitle(OutgoingGroup group) {
        if (group == null || group.rows.isEmpty()) return "";
        String target = group.rows.size() == 1
            ? group.rows.get(0).device
            : (group.rows.size() + " 台设备");

        DeliveryRow active = activeProgressRow(group);
        if (active != null) return statusLabel(active.status) + " · " + progressText(active.sent, active.total);
        Map<String,Integer> counts = new LinkedHashMap<>();
        for (DeliveryRow row : group.rows) counts.put(row.status, counts.getOrDefault(row.status, 0) + 1);
        if (counts.size() == 1) return "发往 " + target + " · " + statusLabel(group.rows.get(0).status);
        StringJoiner parts = new StringJoiner(" · ");
        for (Map.Entry<String,Integer> e : counts.entrySet()) {
            String label = "received".equals(e.getKey()) ? "已收到" : statusLabel(e.getKey());
            parts.add(e.getValue() + " 台" + label);
        }
        return parts.toString();
    }

    public static DeliveryRow activeProgressRow(OutgoingGroup group) {
        if (group == null) return null;
        for (DeliveryRow r : group.rows) {
            if ("sending".equals(r.status)) return r;
        }
        for (DeliveryRow r : group.rows) {
            if ("confirming".equals(r.status)) return r;
        }
        return null;
    }

    public static String statusLabel(String status) {
        if (status == null) return "等待处理";
        switch (status) {
            case "waiting": return "等待上线";
            case "sending": return "发送中";
            case "confirming": return "等待对方确认";
            case "received": return "对方已确认收到";
            case "cancelled": return "已停止";
            case "unavailable": return "源文件不可用";
            case "error": return "发送失败";
            default: return status.isEmpty() ? "等待处理" : status;
        }
    }

    public static String rowDetail(DeliveryRow row) {
        if (row == null) return "";
        if ("sending".equals(row.status)) {
            return progressText(row.sent, row.total);
        }
        if ("confirming".equals(row.status)) {
            return progressText(row.sent, row.total) + " · 未获收件确认";
        }
        if ("received".equals(row.status)) {
            return row.total >= 0 ? ("对方已确认收到 · " + formatBytes(row.total)) : "对方已确认收到";
        }
        if ("cancelled".equals(row.status)) {
            return "已停止发送";
        }
        if ("unavailable".equals(row.status)) {
            return "源文件不可用";
        }
        if ("error".equals(row.status)) {
            return row.sent > 0 ? ("发送失败 · 已传 " + formatBytes(row.sent)) : "发送失败";
        }
        return row.total >= 0 ? ("等待上线 · " + formatBytes(row.total)) : "等待上线";
    }

    public static String progressText(long sent, long total) {
        if (total >= 0) {
            return formatBytes(Math.max(0L, sent)) + " / " + formatBytes(total);
        }
        return "已发送 " + formatBytes(Math.max(0L, sent));
    }

    public static int progressPermille(long sent, long total) {
        if (total <= 0) return -1;
        long clamped = Math.max(0L, Math.min(sent, total));
        return (int) ((clamped * 1000L) / total);
    }

    public static String formatBytes(long n) {
        if (n < 0) return "未知大小";
        if (n < 1024L) return n + " B";
        String[] units = {"KiB", "MiB", "GiB", "TiB"};
        double v = n / 1024.0;
        int idx = 0;
        while (v >= 1024.0 && idx < units.length - 1) {
            v /= 1024.0;
            idx++;
        }
        String formatted = v >= 100.0
            ? String.format(Locale.US, "%.0f", v)
            : String.format(Locale.US, "%.1f", v).replaceFirst("\\.0$", "");
        return formatted + " " + units[idx];
    }

    public static String shortPin(String pin) {
        if (pin == null || pin.isEmpty()) return "";
        return pin.length() > 14 ? pin.substring(0, 8) + "…" + pin.substring(pin.length() - 4) : pin;
    }

    public static String pinGroups(String pin) {
        if (!isHex64(pin)) return "请填写完整的 64 位小写十六进制指纹";
        StringBuilder sb = new StringBuilder(71);
        for (int i = 0; i < 64; i += 8) {
            if (i > 0) sb.append(' ');
            sb.append(pin, i, i + 8);
        }
        return sb.toString();
    }

    public static boolean isHex64(String s) {
        if (s == null || s.length() != 64) return false;
        for (int i = 0; i < 64; i++) {
            char c = s.charAt(i);
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }

    public static String formatClock(long unixSeconds) {
        if (unixSeconds <= 0) return "";
        SimpleDateFormat fmt = new SimpleDateFormat("HH:mm", Locale.US);
        return fmt.format(new Date(unixSeconds * 1000L));
    }

    public static String formatDateGroup(long unixSeconds, long nowMillis) {
        if (unixSeconds <= 0) return "";
        Calendar itemCal = Calendar.getInstance();
        itemCal.setTimeInMillis(unixSeconds * 1000L);
        Calendar nowCal = Calendar.getInstance();
        nowCal.setTimeInMillis(nowMillis);
        if (itemCal.get(Calendar.YEAR) == nowCal.get(Calendar.YEAR)
                && itemCal.get(Calendar.DAY_OF_YEAR) == nowCal.get(Calendar.DAY_OF_YEAR)) {
            return "今天";
        }
        nowCal.add(Calendar.DAY_OF_YEAR, -1);
        if (itemCal.get(Calendar.YEAR) == nowCal.get(Calendar.YEAR)
                && itemCal.get(Calendar.DAY_OF_YEAR) == nowCal.get(Calendar.DAY_OF_YEAR)) {
            return "昨天";
        }
        SimpleDateFormat fmt = new SimpleDateFormat("yyyy-MM-dd", Locale.US);
        return fmt.format(new Date(unixSeconds * 1000L));
    }

    public static String fileCategory(String name) {
        if (name == null) return "file";
        int dot = name.lastIndexOf('.');
        if (dot < 0 || dot == name.length() - 1) return "file";
        String ext = name.substring(dot + 1).toLowerCase(Locale.ROOT);
        switch (ext) {
            case "png": case "jpg": case "jpeg": case "webp": case "gif": case "bmp": case "heic": case "heif":
                return "image";
            case "mp4": case "mov": case "mkv": case "webm": case "avi": case "m4v":
                return "video";
            case "pdf": case "txt": case "md": case "doc": case "docx": case "xls": case "xlsx": case "ppt": case "pptx":
                return "doc";
            default:
                return "file";
        }
    }

    public static String simpleActionJson(String action) {
        return "{\"Action\":" + jsonString(action) + "}";
    }

    public static String cancelDeliveryJson(String itemId, String pin) {
        return "{\"Action\":\"cancelDelivery\",\"ItemID\":" + jsonString(itemId)
            + ",\"Peer\":{\"Pin\":" + jsonString(pin) + "}}";
    }

    public static String revokeJson(String pin) {
        return "{\"Action\":\"revoke\",\"Peer\":{\"Pin\":" + jsonString(pin) + "}}";
    }

    public static String permitJson(String key) {
        return "{\"Action\":\"permit\",\"Peer\":{\"Key\":" + jsonString(key) + "}}";
    }

    public static String approveJson(String pin, String address, String mode, String key) {
        return "{\"Action\":\"approve\",\"Peer\":{\"Pin\":" + jsonString(pin)
            + ",\"Address\":" + jsonString(address)
            + ",\"Mode\":" + jsonString(mode)
            + ",\"Key\":" + jsonString(key) + "}}";
    }

    public static String modeLabel(String mode) {
        if ("lan".equals(mode)) return "同一局域网";
        if ("direct".equals(mode)) return "公网直连";
        if ("relay".equals(mode)) return "自建中继";
        return mode == null ? "" : mode;
    }

    static String jsonString(String s) {
        if (s == null) s = "";
        StringBuilder sb = new StringBuilder(s.length() + 2);
        sb.append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\b': sb.append("\\b"); break;
                case '\f': sb.append("\\f"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) sb.append(String.format(Locale.US, "\\u%04x", (int) c));
                    else sb.append(c);
            }
        }
        sb.append('"');
        return sb.toString();
    }

    @SuppressWarnings("unchecked")
    private static Map<String, Object> asObject(Object o) {
        return o instanceof Map ? (Map<String, Object>) o : Collections.<String, Object>emptyMap();
    }

    @SuppressWarnings("unchecked")
    private static List<Object> asList(Object o) {
        return o instanceof List ? (List<Object>) o : Collections.emptyList();
    }

    private static String str(Object o) {
        return o instanceof String ? (String) o : "";
    }

    private static boolean bool(Object o) {
        return o instanceof Boolean && (Boolean) o;
    }

    private static long num(Object o, long fallback) {
        if (o instanceof Number) return ((Number) o).longValue();
        return fallback;
    }

    // Strict minimal RFC-8259 JSON parser (zero Android/third-party deps).
    static Object parseJson(String text) {
        if (text == null) return null;
        return new JsonReader(text).parse();
    }

    private static final class JsonReader {
        private final String s;
        private int pos;

        JsonReader(String s) { this.s = s; }

        Object parse() {
            skipWs();
            if (pos >= s.length()) return null;
            return readValue();
        }

        private void skipWs() {
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') pos++;
                else break;
            }
        }

        private Object readValue() {
            skipWs();
            if (pos >= s.length()) return null;
            char c = s.charAt(pos);
            if (c == '{') return readObject();
            if (c == '[') return readArray();
            if (c == '"') return readString();
            if (c == 't' && s.startsWith("true", pos)) { pos += 4; return Boolean.TRUE; }
            if (c == 'f' && s.startsWith("false", pos)) { pos += 5; return Boolean.FALSE; }
            if (c == 'n' && s.startsWith("null", pos)) { pos += 4; return null; }
            return readNumber();
        }

        private Map<String, Object> readObject() {
            Map<String, Object> out = new LinkedHashMap<>();
            pos++; // '{'
            skipWs();
            if (pos < s.length() && s.charAt(pos) == '}') { pos++; return out; }
            while (pos < s.length()) {
                skipWs();
                if (pos >= s.length() || s.charAt(pos) != '"') break;
                String k = readString();
                skipWs();
                if (pos >= s.length() || s.charAt(pos) != ':') break;
                pos++;
                Object v = readValue();
                out.put(k, v);
                skipWs();
                if (pos < s.length() && s.charAt(pos) == ',') { pos++; continue; }
                if (pos < s.length() && s.charAt(pos) == '}') { pos++; break; }
                break;
            }
            return out;
        }

        private List<Object> readArray() {
            List<Object> out = new ArrayList<>();
            pos++; // '['
            skipWs();
            if (pos < s.length() && s.charAt(pos) == ']') { pos++; return out; }
            while (pos < s.length()) {
                out.add(readValue());
                skipWs();
                if (pos < s.length() && s.charAt(pos) == ',') { pos++; continue; }
                if (pos < s.length() && s.charAt(pos) == ']') { pos++; break; }
                break;
            }
            return out;
        }

        private String readString() {
            pos++; // '"'
            StringBuilder sb = new StringBuilder();
            while (pos < s.length()) {
                char c = s.charAt(pos++);
                if (c == '"') return sb.toString();
                if (c == '\\' && pos < s.length()) {
                    char e = s.charAt(pos++);
                    switch (e) {
                        case '"': sb.append('"'); break;
                        case '\\': sb.append('\\'); break;
                        case '/': sb.append('/'); break;
                        case 'b': sb.append('\b'); break;
                        case 'f': sb.append('\f'); break;
                        case 'n': sb.append('\n'); break;
                        case 'r': sb.append('\r'); break;
                        case 't': sb.append('\t'); break;
                        case 'u':
                            if (pos + 4 <= s.length()) {
                                int code = Integer.parseInt(s.substring(pos, pos + 4), 16);
                                sb.append((char) code);
                                pos += 4;
                            }
                            break;
                        default: sb.append(e);
                    }
                } else {
                    sb.append(c);
                }
            }
            return sb.toString();
        }

        private Number readNumber() {
            int start = pos;
            if (pos < s.length() && s.charAt(pos) == '-') pos++;
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') pos++;
                else break;
            }
            String token = s.substring(start, pos);
            try {
                if (token.indexOf('.') >= 0 || token.indexOf('e') >= 0 || token.indexOf('E') >= 0) {
                    return Double.valueOf(token);
                }
                return Long.valueOf(token);
            } catch (NumberFormatException ex) {
                return Long.valueOf(0L);
            }
        }
    }
}
