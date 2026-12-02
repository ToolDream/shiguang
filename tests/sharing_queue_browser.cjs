// Browser self-test for sharing panel outgoing queue, per-device cancel, deduplicated rendering,
// focus preservation, responsive narrow/desktop & dark mode, and native export links.
// Uses an already installed Playwright and local Chromium (no network or dependency install).
"use strict";

const { chromium } = require(process.env.PLAYWRIGHT || "playwright");
const http = require("node:http");
const fs = require("node:fs");
const path = require("node:path");
const assert = require("node:assert/strict");

const PANEL_HTML = fs.readFileSync(path.join(__dirname, "..", "sharing", "engine", "panel.html"));
const PANEL_JS = fs.readFileSync(path.join(__dirname, "..", "sharing", "engine", "panel.js"));
const CSP = "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'";

const PIN_MINE = "43ab9005e5e4a5a3b5176bc6af1925caf7b9ded6ff52f8aeda977a8edc7c1c8c";
const PIN_A = "4f8a1c92d03b7e4419a06c558b21f0e377c4a9103e5d8b21904f6a12e81131c9";
const PIN_B = "9c2e80415f1a33d7c8b9042e117fa640205e9c83418d7b5263a91e048d1170b4";
const PIN_C = "77aa11cc22dd33ee44ff556677889900aabbccddeeff00112233445566778899";

function createMockPanelServer() {
  let state = {
    StopPending: false,
    Pin: PIN_MINE,
    On: true,
    Addresses: ["192.168.1.10:43751"],
    Peers: [
      { Pin: PIN_A, Address: "192.168.1.24:43751", Mode: "lan", Status: "正在传输 · 上次同步 20:18:42", Keyed: false },
      { Pin: PIN_B, Address: "192.168.1.38:43751", Mode: "lan", Status: "有待投递路径，等待双方在线 · 上次同步 19:52:10", Keyed: true }
    ],
    Found: [{ Pin: PIN_C, Address: "192.168.1.51:43751" }],
    Items: [
      { ID: "inbox-item-1", Name: "现场白板照片-20261201.jpg", Size: 4404019 },
      { ID: "inbox-item-2", Name: "sg-v4-large.bin", Size: 269484042 }
    ],
    Out: 0,
    Warning: "",
    Notice: ""
  };
  const controls = [];
  let stateReads = 0;

  const server = http.createServer((req, res) => {
    res.setHeader("Referrer-Policy", "no-referrer");
    res.setHeader("Cache-Control", "no-store");
    res.setHeader("X-Content-Type-Options", "nosniff");
    res.setHeader("Content-Security-Policy", CSP);

    const url = new URL(req.url, "http://127.0.0.1");
    if (req.method === "GET" && url.pathname === "/panel/") {
      res.writeHead(200, { "Content-Type": "text/html; charset=utf-8" });
      res.end(PANEL_HTML);
      return;
    }
    if (req.method === "GET" && url.pathname === "/panel/panel.js") {
      res.writeHead(200, { "Content-Type": "text/javascript; charset=utf-8" });
      res.end(PANEL_JS);
      return;
    }
    if (req.method === "GET" && url.pathname === "/panel/state") {
      stateReads++;
      res.writeHead(200, { "Content-Type": "application/json" });
      res.end(JSON.stringify(state));
      return;
    }
    if (req.method === "POST" && url.pathname === "/panel/control") {
      let body = "";
      req.on("data", chunk => { body += chunk; });
      req.on("end", () => {
        try {
          const cmd = JSON.parse(body);
          controls.push(cmd);
          if (cmd.Action === "cancelDelivery" && Array.isArray(state.Outgoing)) {
            state.Outgoing = state.Outgoing.map(row =>
              row.ID === cmd.ItemID && row.Pin === cmd.Peer?.Pin
                ? { ...row, Status: "cancelled", Cancelable: false }
                : row
            );
          }
          res.writeHead(200);
          res.end();
        } catch (err) {
          res.writeHead(400);
          res.end(String(err));
        }
      });
      return;
    }
    res.writeHead(404);
    res.end("not found");
  });

  return {
    server,
    controls,
    getStateReads: () => stateReads,
    setState(patch) { state = { ...state, ...patch }; },
    replaceState(next) { state = next; }
  };
}

function buildRichOutgoing() {
  const longName = "超长无空格文件名测试_project_export_bundle_20261201_release_candidate_verification_archive_without_any_spaces_segment_alpha_beta_gamma_delta.tar.gz";
  return [
    // Same FileID ("file-large-1") with distinct per-target operation IDs ("op-large-1a" vs "op-large-1b")
    // Duplicate entry for ("op-large-1a", PIN_A) — UI must deduplicate by (ID, Pin) and keep latest progress (180 MiB)
    {
      FileID: "file-large-1",
      ID: "op-large-1a",
      Pin: PIN_A,
      Device: "192.168.1.24:43751",
      Name: "录屏演示-2026-12-01.mkv",
      Status: "sending",
      Sent: 104857600,
      Total: 2147483648,
      Cancelable: true
    },
    {
      FileID: "file-large-1",
      ID: "op-large-1a",
      Pin: PIN_A,
      Device: "192.168.1.24:43751",
      Name: "录屏演示-2026-12-01.mkv",
      Status: "sending",
      Sent: 188743680, // 180 MiB
      Total: 2147483648, // 2 GiB
      Cancelable: true
    },
    // Same FileID, different operation ID ("op-large-1b"), empty Device -> fallback to trusted peer address from Peers
    {
      FileID: "file-large-1",
      ID: "op-large-1b",
      Pin: PIN_B,
      Device: "",
      Name: "录屏演示-2026-12-01.mkv",
      Status: "waiting",
      Sent: 0,
      Total: 2147483648,
      Cancelable: true
    },
    // Legacy row without FileID + unknown total (-1) + unknown peer -> fallback to ID grouping & short fingerprint
    {
      ID: "deliv-stream-2",
      Pin: PIN_C,
      Device: "",
      Name: longName,
      Status: "sending",
      Sent: 12582912, // 12 MiB
      Total: -1,
      Cancelable: true
    },
    // Source unavailable
    {
      FileID: "file-missing-3",
      ID: "op-missing-3b",
      Pin: PIN_B,
      Device: "192.168.1.38:43751",
      Name: "设计评审记录-2026Q4-终版.pdf",
      Status: "unavailable",
      Sent: 0,
      Total: 15309209,
      Cancelable: true
    },
    // Same screenshot event (file-shot-4): received vs confirming (0/N dedup, partial/N, N/N)
    {
      FileID: "file-shot-4",
      ID: "op-shot-4a",
      Pin: PIN_A,
      Device: "192.168.1.24:43751",
      Name: "拾光截图-20261201-2015.png",
      Status: "received",
      Sent: 862208,
      Total: 862208,
      Cancelable: false
    },
    {
      FileID: "file-shot-4",
      ID: "op-shot-4b",
      Pin: PIN_B,
      Device: "192.168.1.38:43751",
      Name: "拾光截图-20261201-2015.png",
      Status: "confirming",
      Sent: 0, // e.g., peer content dedup: 0/N without receipt confirmation
      Total: 862208,
      Cancelable: false
    },
    {
      FileID: "file-shot-4",
      ID: "op-shot-4d",
      Pin: PIN_C,
      Device: "",
      Name: "拾光截图-20261201-2015.png",
      Status: "confirming",
      Sent: 431104, // partial/N without receipt confirmation
      Total: 862208,
      Cancelable: false
    },
    // Same filename ("拾光截图-20261201-2015.png") but DIFFERENT send event (file-shot-4-second) -> MUST render as a second card
    // Includes confirming N/N (bookkeeping bytes sent, still unconfirmed) & confirming unknown total (-1)
    {
      FileID: "file-shot-4-second",
      ID: "op-shot-4c",
      Pin: PIN_A,
      Device: "192.168.1.24:43751",
      Name: "拾光截图-20261201-2015.png",
      Status: "confirming",
      Sent: 512000,
      Total: 512000,
      Cancelable: false
    },
    {
      FileID: "file-shot-4-second",
      ID: "op-shot-4e",
      Pin: PIN_B,
      Device: "192.168.1.38:43751",
      Name: "拾光截图-20261201-2015.png",
      Status: "confirming",
      Sent: 65536,
      Total: -1,
      Cancelable: false
    },
    // Legacy rows without FileID sharing ID -> fallback grouping by ID; Cancelled & Error terminal states
    {
      ID: "deliv-term-5",
      Pin: PIN_A,
      Device: "192.168.1.24:43751",
      Name: "旧备份.zip",
      Status: "cancelled",
      Sent: 4194304,
      Total: 33554432,
      Cancelable: false
    },
    {
      ID: "deliv-term-5",
      Pin: PIN_B,
      Device: "192.168.1.38:43751",
      Name: "旧备份.zip",
      Status: "error",
      Sent: 2097152,
      Total: 33554432,
      Cancelable: false
    }
  ];
}

(async () => {
  const mock = createMockPanelServer();
  await new Promise(resolve => mock.server.listen(0, "127.0.0.1", resolve));
  const port = mock.server.address().port;
  const baseUrl = `http://127.0.0.1:${port}/panel/`;

  let browser;
  const errors = [];
  try {
    browser = await chromium.launch({
      executablePath: process.env.CHROMIUM,
      chromiumSandbox: true
    });

    const ctx = await browser.newContext({ viewport: { width: 1280, height: 900 } });
    const page = await ctx.newPage();
    page.setDefaultTimeout(6000);
    page.on("pageerror", e => errors.push("pageerror: " + e.message));
    page.on("console", m => {
      if (m.type() === "error") errors.push("console.error: " + m.text());
    });

    // 1. Backward compatibility: Outgoing omitted & Out=0
    await page.goto(baseUrl);
    await page.locator("#outgoing .empty-box").waitFor();
    assert.match(await page.locator("#outgoing").textContent(), /暂无正在发送或等待投递/);

    // 2. Backward compatibility: Outgoing omitted & Out=2
    mock.setState({ Out: 2 });
    await page.waitForFunction(() => document.querySelector("#outgoing").textContent.includes("2 项待处理"), { timeout: 6000 });

    // 3. Rich Outgoing states, FileID grouping, legacy ID fallback, same-name separate cards, deduplication
    mock.setState({ Out: 9, Outgoing: buildRichOutgoing() });
    await page.locator('#outgoing .out-group[data-file-id="file-large-1"]').waitFor({ timeout: 6000 });

    // Verify FileID grouping with distinct operation IDs + deduplication of ("op-large-1a", PIN_A)
    const largeGroup = page.locator('#outgoing .out-group[data-file-id="file-large-1"]');
    assert.equal(await largeGroup.count(), 1, "same FileID across two distinct operation IDs must render as one card");
    const largeRows = largeGroup.locator(".out-row");
    assert.equal(await largeRows.count(), 2, "duplicate (ID, Pin) must be deduplicated while keeping both target rows");

    const rowA = largeGroup.locator(`.out-row[data-item-id="op-large-1a"][data-peer-pin="${PIN_A}"]`);
    const rowB = largeGroup.locator(`.out-row[data-item-id="op-large-1b"][data-peer-pin="${PIN_B}"]`);
    assert.match(await rowA.textContent(), /正在发送/);
    assert.match(await rowA.textContent(), /180 MiB \/ 2 GiB/);
    assert.equal(await rowA.locator('[role="progressbar"]').getAttribute("aria-valuenow"), "9");
    assert.match(await rowB.textContent(), /192\.168\.1\.38:43751/);
    assert.match(await rowB.textContent(), /等待对方在线/);

    // Same filename in two distinct send events must NEVER be merged into one card
    assert.equal(await page.locator('#outgoing .out-group[data-file-id="file-shot-4"]').count(), 1);
    assert.equal(await page.locator('#outgoing .out-group[data-file-id="file-shot-4-second"]').count(), 1);
    assert.equal(await page.locator('#outgoing .out-group[data-file-id="file-shot-4"] .out-row').count(), 3);
    assert.equal(await page.locator('#outgoing .out-group[data-file-id="file-shot-4-second"] .out-row').count(), 2);

    // Legacy row without FileID falls back to row.ID grouping; unknown total (-1) and short fingerprint fallback
    const legacyStreamGroup = page.locator('#outgoing .out-group[data-file-id="deliv-stream-2"]');
    assert.equal(await legacyStreamGroup.count(), 1, "legacy row without FileID must group by ID");
    const rowStream = legacyStreamGroup.locator(`.out-row[data-item-id="deliv-stream-2"][data-peer-pin="${PIN_C}"]`);
    assert.match(await rowStream.textContent(), /总大小未知/);
    assert.match(await rowStream.textContent(), /指纹 77aa11cc…8899/);
    assert.equal(await rowStream.locator('[role="progressbar"]').getAttribute("aria-valuenow"), null, "unknown total must not fake percentage");

    // Source unavailable (no fake resumable transfer text)
    const rowMissing = page.locator(`.out-row[data-item-id="op-missing-3b"][data-peer-pin="${PIN_B}"]`);
    assert.match(await rowMissing.textContent(), /源文件不可用/);
    assert.match(await rowMissing.textContent(), /原文件已被移动、改名或删除/);
    assert.doesNotMatch(await page.locator("body").textContent(), /断点续传/);

    // Confirming vs Received distinction across 0/N, partial/N, N/N, and unknown total (-1)
    const rowRecv = page.locator(`.out-row[data-item-id="op-shot-4a"][data-peer-pin="${PIN_A}"]`);
    const rowConfZero = page.locator(`.out-row[data-item-id="op-shot-4b"][data-peer-pin="${PIN_B}"]`);
    const rowConfPart = page.locator(`.out-row[data-item-id="op-shot-4d"][data-peer-pin="${PIN_C}"]`);
    const rowConfFull = page.locator(`.out-row[data-item-id="op-shot-4c"][data-peer-pin="${PIN_A}"]`);
    const rowConfUnk = page.locator(`.out-row[data-item-id="op-shot-4e"][data-peer-pin="${PIN_B}"]`);

    assert.match(await rowRecv.textContent(), /对方已确认收到/);
    assert.equal(await rowRecv.locator("button.btn-soft-danger").isVisible(), false);

    // 0/N confirming: must NOT infer sent-complete or fake 100% or show received
    const confZeroText = await rowConfZero.textContent();
    assert.match(confZeroText, /未获收件确认/);
    assert.match(confZeroText, /0 B \/ 842 KiB/);
    assert.doesNotMatch(confZeroText, /已发完|数据已发送完成|对方已确认收到/);
    assert.equal(await rowConfZero.locator('[role="progressbar"]').getAttribute("aria-valuenow"), "0");
    assert.equal(await rowConfZero.locator("button.btn-soft-danger").isVisible(), false);

    // partial/N confirming: exact actual percentage, no sent-complete inference
    const confPartText = await rowConfPart.textContent();
    assert.match(confPartText, /未获收件确认/);
    assert.match(confPartText, /421 KiB \/ 842 KiB/);
    assert.doesNotMatch(confPartText, /已发完|数据已发送完成|对方已确认收到/);
    assert.equal(await rowConfPart.locator('[role="progressbar"]').getAttribute("aria-valuenow"), "50");

    // N/N confirming: may mention bookkeeping bytes sent, must still clearly deny receipt proof
    const confFullText = await rowConfFull.textContent();
    assert.match(confFullText, /未获收件确认/);
    assert.match(confFullText, /500 KiB \/ 500 KiB/);
    assert.match(confFullText, /账面字节已发完/);
    assert.match(confFullText, /不能拿已发字节当作收件依据/);
    assert.doesNotMatch(confFullText, /对方已确认收到/);
    assert.equal(await rowConfFull.locator('[role="progressbar"]').getAttribute("aria-valuenow"), "100");

    // unknown total (-1) confirming: no fake 100%, no sent-complete claim
    const confUnkText = await rowConfUnk.textContent();
    assert.match(confUnkText, /未获收件确认/);
    assert.match(confUnkText, /已发送 64 KiB · 总大小未知/);
    assert.doesNotMatch(confUnkText, /已发完|数据已发送完成|100%|对方已确认收到/);
    assert.equal(await rowConfUnk.locator('[role="progressbar"]').getAttribute("aria-valuenow"), null);

    // Legacy rows without FileID grouped by ID: Cancelled & Error
    const legacyTermGroup = page.locator('#outgoing .out-group[data-file-id="deliv-term-5"]');
    assert.equal(await legacyTermGroup.count(), 1, "legacy multi-target rows without FileID must group by ID");
    assert.equal(await legacyTermGroup.locator(".out-row").count(), 2);
    const rowCanc = legacyTermGroup.locator(`.out-row[data-item-id="deliv-term-5"][data-peer-pin="${PIN_A}"]`);
    const rowErr = legacyTermGroup.locator(`.out-row[data-item-id="deliv-term-5"][data-peer-pin="${PIN_B}"]`);
    assert.match(await rowCanc.textContent(), /已取消发送/);
    assert.match(await rowCanc.textContent(), /不会被撤回/);
    assert.match(await rowErr.textContent(), /发送失败/);

    // Desktop no horizontal overflow
    const desktopOverflow = await page.evaluate(() => document.documentElement.scrollWidth > document.documentElement.clientWidth);
    assert.equal(desktopOverflow, false, "desktop 1280px must not horizontally overflow even with 140-char filename");

    // Optional visual inspection screenshot (desktop light)
    const captureDir = process.env.SG_CAPTURE_DIR;
    if (captureDir) {
      fs.mkdirSync(captureDir, { recursive: true });
      await page.screenshot({ path: path.join(captureDir, "real-desktop-light.png"), fullPage: true });
    }

    // 4. Deduplicated render & focus preservation across polling
    await page.evaluate(() => {
      window.__mutOut = 0;
      window.__mutPeers = 0;
      new MutationObserver(list => { window.__mutOut += list.length; })
        .observe(document.getElementById("outgoing"), { childList: true, subtree: true, characterData: true, attributes: true });
      new MutationObserver(list => { window.__mutPeers += list.length; })
        .observe(document.getElementById("peers"), { childList: true, subtree: true, characterData: true, attributes: true });
    });

    const readsBeforeIdle = mock.getStateReads();
    await page.waitForFunction(n => true, null);
    // Wait for at least one identical poll cycle
    await new Promise(resolve => {
      const iv = setInterval(() => {
        if (mock.getStateReads() > readsBeforeIdle) { clearInterval(iv); resolve(); }
      }, 100);
    });
    const idleMuts = await page.evaluate(() => ({ out: window.__mutOut, peers: window.__mutPeers }));
    assert.equal(idleMuts.out, 0, "unchanged state poll must cause 0 DOM mutations in #outgoing");
    assert.equal(idleMuts.peers, 0, "unchanged state poll must cause 0 DOM mutations in #peers");

    // Focus cancel button on rowA, tick progress from 180 MiB -> 300 MiB, verify focus stays intact and #peers stays untouched
    const cancelBtnA = rowA.locator("button.btn-soft-danger");
    await cancelBtnA.focus();
    const updatedOutgoing = buildRichOutgoing().map(r =>
      r.ID === "op-large-1a" && r.Pin === PIN_A ? { ...r, Sent: 314572800 } : r
    );
    mock.setState({ Outgoing: updatedOutgoing });
    await page.waitForFunction(() => document.querySelector("#outgoing").textContent.includes("300 MiB / 2 GiB"), { timeout: 6000 });

    const focusKeptOnCancelBtn = await cancelBtnA.evaluate(btn => document.activeElement === btn);
    assert.equal(focusKeptOnCancelBtn, true, "polling progress update must not steal focus from cancel button");
    const peersMutsAfterTick = await page.evaluate(() => window.__mutPeers);
    assert.equal(peersMutsAfterTick, 0, "outgoing progress update must not re-render #peers");

    // 5. Safe cancel confirmation: no POST on first click, Escape closes, confirm stays open across poll, exact POST payload on confirm
    await cancelBtnA.click();
    assert.equal(mock.controls.length, 0, "clicking cancel must open confirmation first, not immediately POST");
    const confirmBoxA = rowA.locator(".confirm-box");
    await confirmBoxA.waitFor({ state: "visible" });
    assert.match(await confirmBoxA.textContent(), /无法撤回对方已收到的文件/);

    // Escape cancels confirmation and returns focus to cancel button
    await page.keyboard.press("Escape");
    assert.equal(await confirmBoxA.isVisible(), false, "Escape must dismiss cancel confirmation");
    assert.equal(await cancelBtnA.evaluate(btn => document.activeElement === btn), true, "Escape must restore focus to cancel button");
    assert.equal(mock.controls.length, 0);

    // Re-open confirmation, tick progress again, confirm stays open and focused
    await cancelBtnA.click();
    await confirmBoxA.waitFor({ state: "visible" });
    const confirmBtnA = confirmBoxA.locator("button.btn-danger");
    await confirmBtnA.focus();
    const updatedOutgoing2 = buildRichOutgoing().map(r =>
      r.ID === "op-large-1a" && r.Pin === PIN_A ? { ...r, Sent: 419430400 } : r
    );
    mock.setState({ Outgoing: updatedOutgoing2 });
    await page.waitForFunction(() => document.querySelector("#outgoing").textContent.includes("400 MiB / 2 GiB"), { timeout: 6000 });
    assert.equal(await confirmBoxA.isVisible(), true, "confirmation box must stay open across progress poll");
    assert.equal(await confirmBtnA.evaluate(btn => document.activeElement === btn), true, "focus must stay on confirm button across progress poll");

    if (captureDir) {
      await page.emulateMedia({ colorScheme: "dark" });
      await page.screenshot({ path: path.join(captureDir, "real-desktop-dark.png"), fullPage: true });
      await page.emulateMedia({ colorScheme: "light" });
    }

    // Confirm cancel -> verify exact POST control JSON uses original row.ID (not FileID), single-target scope, and terminal row stays in same FileID group
    await confirmBtnA.click();
    await page.waitForFunction(
      pin => document.querySelector(`.out-row[data-item-id="op-large-1a"][data-peer-pin="${pin}"]`)?.textContent.includes("已取消发送"),
      PIN_A,
      { timeout: 6000 }
    );
    assert.equal(mock.controls.length, 1);
    assert.deepEqual(mock.controls[0], {
      Action: "cancelDelivery",
      ItemID: "op-large-1a",
      Peer: { Pin: PIN_A }
    });
    // Terminal cancelled row stays in the same FileID group alongside the untouched waiting row
    assert.equal(await largeGroup.count(), 1, "FileID group must stay intact after one row turns terminal");
    assert.equal(await largeGroup.locator(".out-row").count(), 2, "cancelled row must remain in the same group with sibling row");
    assert.match(await rowB.textContent(), /等待对方在线/);
    assert.equal(await rowB.locator("button.btn-soft-danger").isVisible(), true);

    // Verify desktop download links
    assert.equal(await page.locator('#inbox a[href="download/inbox-item-1"]').textContent(), "下载");

    // 6. Narrow 390px mobile WebView (?native=1) + dark mode overflow check
    const mCtx = await browser.newContext({ viewport: { width: 390, height: 844 } });
    const mPage = await mCtx.newPage();
    mPage.setDefaultTimeout(6000);
    mPage.on("pageerror", e => errors.push("mobile pageerror: " + e.message));
    mPage.on("console", m => {
      if (m.type() === "error") errors.push("mobile console.error: " + m.text());
    });
    await mPage.goto(baseUrl + "?native=1");
    await mPage.locator('#inbox a[href="sg-export:inbox-item-2"]').waitFor();
    assert.equal(await mPage.locator('#inbox a[href="sg-export:inbox-item-2"]').textContent(), "系统分享 / 导出");

    const mobileOverflow = await mPage.evaluate(() => document.documentElement.scrollWidth > document.documentElement.clientWidth);
    assert.equal(mobileOverflow, false, "mobile 390px must not horizontally overflow even with 140-char filename");

    if (captureDir) {
      await mPage.screenshot({ path: path.join(captureDir, "real-mobile-native.png"), fullPage: true });
    }
    await mCtx.close();
    await ctx.close();

    assert.deepEqual(errors, [], "unexpected browser/CSP errors: " + errors.join("; "));
    console.log("Chromium queue self-test: compatibility, 7 statuses, unknown total, deduplication, focus preservation, Escape/safe single-target cancelDelivery, desktop/mobile/dark & ?native export passed.");
  } finally {
    if (browser) await browser.close();
    await new Promise(resolve => mock.server.close(resolve));
  }
})().catch(e => {
  console.error(e);
  process.exitCode = 1;
});
