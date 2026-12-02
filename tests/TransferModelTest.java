import org.shiguang.share.TransferModel;
import java.util.*;

public final class TransferModelTest {
    private static void check(boolean ok, String msg) {
        if (!ok) throw new AssertionError(msg);
    }

    public static void main(String[] args) {
        String pinA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        String pinB = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
        String pinC = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
        String fileGroup = "1111111111111111111111111111111111111111111111111111111111111111";
        String delivB = "2222222222222222222222222222222222222222222222222222222222222222";
        String delivC = "3333333333333333333333333333333333333333333333333333333333333333";
        String inboxId = "4444444444444444444444444444444444444444444444444444444444444444";

        String json = "{"
            + "\"Pin\":\"" + pinA + "\","
            + "\"On\":true,"
            + "\"StopPending\":false,"
            + "\"Out\":1,"
            + "\"Notice\":\"已加入发送队列\","
            + "\"Warning\":\"\","
            + "\"Addresses\":[\"192.168.1.10:43751\"],"
            + "\"Found\":[{\"Pin\":\"" + pinB + "\",\"Address\":\"192.168.1.20:43751\"}],"
            + "\"Peers\":["
            + "{\"Pin\":\"" + pinB + "\",\"Address\":\"192.168.1.20:43751\",\"Mode\":\"lan\",\"Status\":\"上次同步 14:36:00\",\"Keyed\":false},"
            + "{\"Pin\":\"" + pinC + "\",\"Address\":\"192.168.1.30:43751\",\"Mode\":\"direct\",\"Status\":\"正在传输\",\"Keyed\":true}"
            + "],"
            + "\"Items\":[{\"ID\":\"" + inboxId + "\",\"Name\":\"山间日落.png\",\"Size\":1048576,\"Created\":1764650000}],"
            + "\"Outgoing\":["
            + "{\"FileID\":\"" + fileGroup + "\",\"ID\":\"" + delivB + "\",\"Pin\":\"" + pinB + "\",\"Device\":\"192.168.1.20:43751\",\"Name\":\"产品演示.mp4\",\"Status\":\"confirming\",\"Sent\":2097152,\"Total\":2097152,\"Created\":1764650100,\"Cancelable\":true},"
            + "{\"FileID\":\"" + fileGroup + "\",\"ID\":\"" + delivC + "\",\"Pin\":\"" + pinC + "\",\"Device\":\"192.168.1.30:43751\",\"Name\":\"产品演示.mp4\",\"Status\":\"waiting\",\"Sent\":0,\"Total\":2097152,\"Created\":1764650100,\"Cancelable\":true}"
            + "]}";

        TransferModel.State state = TransferModel.parseState(json);
        check(state.on, "expected on=true");
        check(!state.stopPending, "expected stopPending=false");
        check(pinA.equals(state.pin), "pin mismatch");
        check(state.peers.size() == 2, "expected 2 peers");
        check(state.found.size() == 1, "expected 1 found device");
        check(state.items.size() == 1, "expected 1 inbox item");

        // Must group 2 targets of the same FileID into ONE outgoing file row
        List<TransferModel.OutgoingGroup> groups = TransferModel.groupOutgoing(state.outgoing, state.peers);
        check(groups.size() == 1, "must collapse per-target rows into 1 file row, got " + groups.size());
        TransferModel.OutgoingGroup g = groups.get(0);
        check(fileGroup.equals(g.fileId), "group fileId mismatch");
        check(g.rows.size() == 2, "group must preserve both destination rows");
        check(g.created == 1764650100L, "group must preserve real created timestamp");

        // 100% written in confirming state MUST NOT be reported as received
        TransferModel.DeliveryRow rowB = g.rows.get(0);
        check("confirming".equals(rowB.status), "rowB status");
        String labelB = TransferModel.statusLabel(rowB.status);
        check(!labelB.contains("已收到"), "confirming must never claim received: " + labelB);
        check(rowB.cancelable, "confirming row must remain cancelable");

        // Cancel payload must bind exact (row.ID, row.Pin), NEVER FileID
        String cancelJson = TransferModel.cancelDeliveryJson(rowB.id, rowB.pin);
        check(cancelJson.contains("\"Action\":\"cancelDelivery\""), "action missing");
        check(cancelJson.contains("\"ItemID\":\"" + delivB + "\""), "row ID missing");
        check(cancelJson.contains("\"Pin\":\"" + pinB + "\""), "pin missing");
        check(!cancelJson.contains(fileGroup), "cancel must not use FileID");

        // Unified feed: 1 outgoing file + 1 inbox item = 2 rows, newest first
        List<TransferModel.FeedEntry> feed = TransferModel.buildFeed(state);
        check(feed.size() == 2, "feed must have 2 file rows");
        check(feed.get(0).isOutgoing && "产品演示.mp4".equals(feed.get(0).name), "newest outgoing first");
        check(!feed.get(1).isOutgoing && "山间日落.png".equals(feed.get(1).name), "inbox second");

        // Honesty: inbox item must not fabricate a sender name
        String inboxSub = TransferModel.inboxSubtitle(state.items.get(0));
        check(!inboxSub.contains("来自我的"), "must not fabricate sender: " + inboxSub);
        check(inboxSub.contains("1 MiB"), "should show real size: " + inboxSub);

        // Honesty: status line must not fabricate "在线" count
        String statusFact = TransferModel.connectionFact(state);
        check(statusFact.contains("共享已开启"), "must show sharing on: " + statusFact);
        check(!statusFact.contains("在线"), "must not fabricate online count: " + statusFact);

        // StopPending state must clearly show unsaved stop
        TransferModel.State pending = TransferModel.parseState("{\"On\":false,\"StopPending\":true,\"Pin\":\"" + pinA + "\"}");
        check(pending.stopPending && !pending.on, "stopPending parse");
        check(TransferModel.connectionFact(pending).contains("关闭尚未保存"), "stopPending fact");

        // Zero created timestamp must not fabricate a clock time
        check(TransferModel.formatClock(0).isEmpty(), "zero timestamp must produce empty clock");
        check(TransferModel.formatDateGroup(0, System.currentTimeMillis()).isEmpty(), "zero timestamp must produce empty group");

        // Control reply parsing (both success and error with escapes)
        TransferModel.ControlReply ok = TransferModel.parseControlReply("{\"ok\":true,\"permit\":\"abcd\"}");
        check(ok.ok && "abcd".equals(ok.permit), "permit reply parse");
        TransferModel.ControlReply err = TransferModel.parseControlReply("{\"ok\":false,\"error\":\"取消失败：\\\"存储只读\\\"\"}");
        check(!err.ok && err.error.contains("\"存储只读\""), "error escape parse: " + err.error);

        // Approve JSON must escape strings safely and validate 64-hex pin
        check(TransferModel.isHex64(pinA), "valid 64-hex");
        check(!TransferModel.isHex64("ABCD" + pinA.substring(4)), "uppercase must fail hex64");
        String approve = TransferModel.approveJson(pinB, "192.168.1.20:43751", "lan", "");
        check(approve.contains("\"Action\":\"approve\""), "approve action");

        String mixed = json.replace("\"confirming\"", "\"received\"").replace("\"waiting\"", "\"cancelled\"");
        String summary = TransferModel.outgoingSubtitle(TransferModel.buildFeed(TransferModel.parseState(mixed)).get(0).outgoing);
        check(summary.contains("1 台已收到") && summary.contains("1 台已停止"), "mixed terminal outcomes: " + summary);
        System.out.println("TransferModelTest passed");
    }
}
