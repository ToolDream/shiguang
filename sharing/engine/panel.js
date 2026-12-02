"use strict";

const el = id => document.getElementById(id);
const native = new URLSearchParams(location.search).has("native");

let stopPending = false;
let enabled = false;
let confirmed = "";
let lastNearSig = "";
let lastPeersSig = "";
let lastInboxSig = "";
let lastOutgoingSig = "";
let pendingCancelKey = "";
const cancellingKeys = new Set();
const outgoingGroups = new Map();

function peerForm() {
  return {
    Pin: el("pin").value.trim(),
    Address: el("addr").value.trim(),
    Mode: el("mode").value,
    Key: el("key").value.trim()
  };
}

function pinLabel(pin) {
  return /^[a-f0-9]{64}$/.test(pin) ? pin.match(/.{8}/g).join(" ") : "请填写完整的 64 位指纹";
}

function shortPin(pin) {
  if (!pin) return "";
  return pin.length > 14 ? pin.slice(0, 8) + "…" + pin.slice(-4) : pin;
}

function formatBytes(n) {
  if (typeof n !== "number" || !Number.isFinite(n) || n < 0) return "未知大小";
  if (n < 1024) return Math.round(n) + " B";
  const units = ["KiB", "MiB", "GiB", "TiB"];
  let v = n / 1024;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  const num = v >= 100 ? v.toFixed(0) : v.toFixed(1).replace(/\.0$/, "");
  return num + " " + units[i];
}

function unconfirm() {
  confirmed = "";
  el("checked").checked = false;
  el("verifyPin").textContent = pinLabel(peerForm().Pin);
}

el("checked").onchange = () => {
  const p = peerForm();
  const label = pinLabel(p.Pin);
  if (el("checked").checked && (!/^[a-f0-9]{64}$/.test(p.Pin) || el("verifyPin").textContent !== label)) {
    unconfirm();
    el("error").textContent = "请核对当前显示的完整指纹，再次确认";
    return;
  }
  confirmed = el("checked").checked ? JSON.stringify(p) : "";
};

for (const id of ["pin", "addr", "key", "mode"]) {
  el(id).addEventListener("input", unconfirm);
}

async function control(Action, Peer, extra) {
  const payload = { Action };
  if (extra && extra.ItemID !== undefined) payload.ItemID = extra.ItemID;
  if (Peer !== undefined) payload.Peer = Peer;
  const r = await fetch("control", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload)
  });
  if (!r.ok) throw Error(await r.text());
  return r.text();
}

async function command(Action, Peer, extra) {
  try {
    await control(Action, Peer, extra);
    el("error").textContent = "";
    await refresh();
    return true;
  } catch (e) {
    el("error").textContent = e.message;
    await refresh();
    return false;
  }
}

function makeButton(title, fn, className) {
  const b = document.createElement("button");
  b.type = "button";
  b.textContent = title;
  if (className) b.className = className;
  b.onclick = fn;
  return b;
}

function fill(pin, addr) {
  el("pin").value = pin;
  el("addr").value = addr;
  el("mode").value = "lan";
  el("relaytools").hidden = true;
  el("permit").value = "";
  unconfirm();
}

function statusMeta(status) {
  switch (status) {
    case "waiting":
      return { label: "等待对方在线", cls: "st-waiting", note: "等待对方在线或空闲后自动开始发送", tone: "" };
    case "sending":
      return { label: "正在发送", cls: "st-sending", note: "", tone: "" };
    case "unavailable":
      return { label: "源文件不可用", cls: "st-unavailable", note: "原文件已被移动、改名或删除，无法继续读取与投递", tone: "warn" };
    case "confirming":
      return { label: "未获收件确认", cls: "st-confirming", note: "尚未获得该文件的收件确认；对端去重或无单件回执时可能不会补发确认，不能据此判定已送达", tone: "warn" };
    case "received":
      return { label: "对方已确认收到", cls: "st-received", note: "对方已完整接收并确认", tone: "" };
    case "cancelled":
      return { label: "已取消发送", cls: "st-cancelled", note: "已停止向该设备发送；如对方此前已收到文件，不会被撤回", tone: "" };
    case "error":
      return { label: "发送失败", cls: "st-error", note: "本次投递未能完成，请检查连接或剩余空间", tone: "err" };
    default:
      return { label: status ? "状态：" + status : "等待处理", cls: "st-waiting", note: "", tone: "" };
  }
}

function resolveDeviceName(row, peerAddrMap) {
  if (typeof row.Device === "string" && row.Device.trim()) return row.Device.trim();
  const pin = typeof row.Pin === "string" ? row.Pin.trim() : "";
  if (pin && peerAddrMap.has(pin) && peerAddrMap.get(pin)) return peerAddrMap.get(pin);
  if (pin) return "指纹 " + shortPin(pin);
  return "未命名目标";
}

function normalizeOutgoing(rawList, peerAddrMap) {
  const groups = [];
  const byGroup = new Map();
  const seenRows = new Map();
  for (const raw of rawList) {
    if (!raw || typeof raw !== "object") continue;
    const id = String(raw.ID ?? "");
    const rawFileId = typeof raw.FileID === "string" ? raw.FileID.trim() : "";
    const groupId = rawFileId || id;
    const pin = String(raw.Pin ?? "");
    if (!id && !groupId && !pin) continue;
    const name = typeof raw.Name === "string" && raw.Name.trim() ? raw.Name.trim() : "未命名文件";
    const status = typeof raw.Status === "string" ? raw.Status.trim() : "";
    const sent = typeof raw.Sent === "number" && Number.isFinite(raw.Sent) && raw.Sent >= 0 ? raw.Sent : 0;
    const total = typeof raw.Total === "number" && Number.isFinite(raw.Total) ? raw.Total : -1;
    const cancelable = Boolean(raw.Cancelable);
    const device = resolveDeviceName(raw, peerAddrMap);
    const key = id + "\0" + pin;

    const normalized = { key, id, fileId: groupId, pin, device, name, status, sent, total, cancelable };
    if (seenRows.has(key)) {
      const prev = seenRows.get(key);
      prev.group.rows[prev.index] = normalized;
      if (prev.group.total < 0 && total >= 0) prev.group.total = total;
      continue;
    }

    let g = byGroup.get(groupId);
    if (!g) {
      g = { id: groupId, name, total, rows: [] };
      byGroup.set(groupId, g);
      groups.push(g);
    } else if (g.total < 0 && total >= 0) {
      g.total = total;
    }

    seenRows.set(key, { group: g, index: g.rows.length });
    g.rows.push(normalized);
  }
  return groups;
}

function setTextIfChanged(node, text) {
  if (node.textContent !== text) node.textContent = text;
}

function createRowController(row) {
  const root = document.createElement("div");
  root.className = "out-row";
  root.dataset.deliveryKey = row.key;
  root.dataset.itemId = row.id;
  root.dataset.fileId = row.fileId;
  root.dataset.peerPin = row.pin;

  const top = document.createElement("div");
  top.className = "out-row-top";

  const info = document.createElement("div");
  info.className = "out-target-info";

  const deviceEl = document.createElement("span");
  deviceEl.className = "out-device";

  const pinEl = document.createElement("span");
  pinEl.className = "out-pin mono";

  const badge = document.createElement("span");
  badge.className = "badge";

  info.append(deviceEl, pinEl, badge);

  const cancelBtn = document.createElement("button");
  cancelBtn.type = "button";
  cancelBtn.className = "btn-soft-danger";
  cancelBtn.textContent = "取消发给此设备";

  top.append(info, cancelBtn);

  const progressWrap = document.createElement("div");
  progressWrap.className = "out-progress";

  const progressMeta = document.createElement("div");
  progressMeta.className = "out-progress-meta mono";
  const progressLeft = document.createElement("span");
  const progressRight = document.createElement("span");
  progressMeta.append(progressLeft, progressRight);

  const track = document.createElement("div");
  track.className = "out-track";
  track.setAttribute("role", "progressbar");
  track.setAttribute("aria-valuemin", "0");
  track.setAttribute("aria-valuemax", "100");
  const fillBar = document.createElement("div");
  fillBar.className = "out-fill";
  track.append(fillBar);

  progressWrap.append(progressMeta, track);

  const noteEl = document.createElement("p");
  noteEl.className = "out-note";

  const confirmBox = document.createElement("div");
  confirmBox.className = "confirm-box";
  confirmBox.hidden = true;
  confirmBox.setAttribute("role", "group");

  const confirmMsg = document.createElement("p");
  confirmMsg.className = "confirm-msg";

  const confirmBtns = document.createElement("div");
  confirmBtns.className = "confirm-btns";

  const confirmBtn = document.createElement("button");
  confirmBtn.type = "button";
  confirmBtn.className = "btn-danger";
  confirmBtn.textContent = "确认取消";

  const keepBtn = document.createElement("button");
  keepBtn.type = "button";
  keepBtn.className = "btn-subtle";
  keepBtn.textContent = "暂不取消";

  confirmBtns.append(confirmBtn, keepBtn);
  confirmBox.append(confirmMsg, confirmBtns);

  root.append(top, progressWrap, noteEl, confirmBox);

  const ctrl = {
    el: root,
    row,
    deviceEl,
    pinEl,
    badge,
    cancelBtn,
    progressWrap,
    progressLeft,
    progressRight,
    track,
    fillBar,
    noteEl,
    confirmBox,
    confirmMsg,
    confirmBtn,
    keepBtn
  };

  cancelBtn.onclick = () => {
    if (!ctrl.row.cancelable || cancellingKeys.has(ctrl.row.key)) return;
    pendingCancelKey = pendingCancelKey === ctrl.row.key ? "" : ctrl.row.key;
    syncAllConfirmStates();
    if (pendingCancelKey === ctrl.row.key) keepBtn.focus();
  };

  keepBtn.onclick = () => {
    if (pendingCancelKey === ctrl.row.key) {
      pendingCancelKey = "";
      syncAllConfirmStates();
      if (!cancelBtn.hidden) cancelBtn.focus();
    }
  };

  confirmBox.addEventListener("keydown", ev => {
    if (ev.key === "Escape") {
      ev.preventDefault();
      keepBtn.click();
    }
  });

  confirmBtn.onclick = async () => {
    const cur = ctrl.row;
    if (!cur.cancelable || cancellingKeys.has(cur.key)) return;
    cancellingKeys.add(cur.key);
    syncRowConfirmState(ctrl);
    const ok = await command("cancelDelivery", { Pin: cur.pin }, { ItemID: cur.id });
    cancellingKeys.delete(cur.key);
    if (ok && pendingCancelKey === cur.key) pendingCancelKey = "";
    syncAllConfirmStates();
  };

  updateRowController(ctrl, row);
  return ctrl;
}

function syncRowConfirmState(ctrl) {
  const r = ctrl.row;
  const busy = cancellingKeys.has(r.key);
  const open = r.cancelable && pendingCancelKey === r.key;

  ctrl.cancelBtn.hidden = !r.cancelable;
  ctrl.cancelBtn.disabled = busy;
  ctrl.cancelBtn.setAttribute("aria-expanded", open ? "true" : "false");

  ctrl.confirmBox.hidden = !open;
  if (open) {
    setTextIfChanged(
      ctrl.confirmMsg,
      "仅停止向「" + r.device + "」发送「" + r.name + "」，不影响其他文件或设备，也无法撤回对方已收到的文件。"
    );
    ctrl.confirmBox.setAttribute("aria-label", "确认取消向 " + r.device + " 发送 " + r.name);
  }
  ctrl.confirmBtn.disabled = busy;
  ctrl.keepBtn.disabled = busy;
  setTextIfChanged(ctrl.confirmBtn, busy ? "取消中…" : "确认取消");
}

function syncAllConfirmStates() {
  for (const g of outgoingGroups.values()) {
    for (const ctrl of g.rows.values()) syncRowConfirmState(ctrl);
  }
}

function updateRowController(ctrl, row) {
  ctrl.row = row;
  const meta = statusMeta(row.status);

  setTextIfChanged(ctrl.deviceEl, row.device);
  ctrl.deviceEl.title = row.device;

  const sp = shortPin(row.pin);
  if (sp && !row.device.includes(sp)) {
    ctrl.pinEl.hidden = false;
    setTextIfChanged(ctrl.pinEl, "指纹 " + sp);
    ctrl.pinEl.title = row.pin;
  } else {
    ctrl.pinEl.hidden = true;
  }

  setTextIfChanged(ctrl.badge, meta.label);
  const badgeCls = "badge " + meta.cls;
  if (ctrl.badge.className !== badgeCls) ctrl.badge.className = badgeCls;

  const cancelAria = "取消向 " + row.device + " 发送 " + row.name;
  if (ctrl.cancelBtn.getAttribute("aria-label") !== cancelAria) {
    ctrl.cancelBtn.setAttribute("aria-label", cancelAria);
  }

  const showProgress = row.status === "sending" || row.status === "confirming" || (row.status === "waiting" && row.sent > 0);
  ctrl.progressWrap.hidden = !showProgress;
  if (showProgress) {
    if (row.total > 0) {
      const clampedSent = Math.min(row.sent, row.total);
      const pct = Math.min(100, Math.max(0, (clampedSent / row.total) * 100));
      const pctLabel = pct === 0 || pct === 100 ? Math.round(pct) + "%" : pct.toFixed(1) + "%";
      setTextIfChanged(ctrl.progressLeft, formatBytes(row.sent) + " / " + formatBytes(row.total));
      const rightLabel = row.status === "confirming"
        ? (row.sent >= row.total ? "账面字节 100% · 未获确认" : pctLabel + " · 未获确认")
        : pctLabel;
      setTextIfChanged(ctrl.progressRight, rightLabel);
      ctrl.track.classList.remove("indeterminate");
      ctrl.track.setAttribute("aria-valuenow", String(Math.round(pct)));
      ctrl.track.setAttribute("aria-valuetext", formatBytes(row.sent) + " / " + formatBytes(row.total) + " (" + rightLabel + ")");
      ctrl.fillBar.style.width = pct.toFixed(1) + "%";
    } else if (row.total === 0) {
      setTextIfChanged(ctrl.progressLeft, formatBytes(row.sent) + " / 0 B");
      const rightLabel = row.status === "confirming" ? "未获确认" : "0%";
      setTextIfChanged(ctrl.progressRight, rightLabel);
      ctrl.track.classList.remove("indeterminate");
      ctrl.track.removeAttribute("aria-valuenow");
      ctrl.track.setAttribute("aria-valuetext", formatBytes(row.sent) + " / 0 B（" + rightLabel + "）");
      ctrl.fillBar.style.width = "0%";
    } else {
      setTextIfChanged(ctrl.progressLeft, "已发送 " + formatBytes(row.sent) + " · 总大小未知");
      setTextIfChanged(ctrl.progressRight, row.status === "confirming" ? "未获确认" : "传输中");
      if (row.status === "sending") {
        ctrl.track.classList.add("indeterminate");
        ctrl.fillBar.style.width = "";
      } else {
        ctrl.track.classList.remove("indeterminate");
        ctrl.fillBar.style.width = "0%";
      }
      ctrl.track.removeAttribute("aria-valuenow");
      ctrl.track.setAttribute("aria-valuetext", "已发送 " + formatBytes(row.sent) + "，总大小未知");
    }
    ctrl.track.setAttribute("aria-label", row.name + " 发送给 " + row.device + " 的进度");
  }

  let noteText = meta.note;
  if (row.status === "waiting" && row.total >= 0) {
    noteText = meta.note + "（" + formatBytes(row.sent) + " / " + formatBytes(row.total) + "）";
  } else if (row.status === "confirming" && row.total > 0 && row.sent >= row.total) {
    noteText = "账面字节已发完，但尚未获得该文件的收件确认，不能拿已发字节当作收件依据";
  } else if (row.status === "received" && row.total >= 0) {
    noteText = meta.note + "（" + formatBytes(row.total) + "）";
  } else if (row.status === "error" && row.sent > 0) {
    noteText = meta.note + "（已传输 " + formatBytes(row.sent) + (row.total >= 0 ? " / " + formatBytes(row.total) : "") + "）";
  }
  ctrl.noteEl.hidden = !noteText;
  if (noteText) {
    setTextIfChanged(ctrl.noteEl, noteText);
    const noteCls = "out-note" + (meta.tone ? " " + meta.tone : "");
    if (ctrl.noteEl.className !== noteCls) ctrl.noteEl.className = noteCls;
  }

  if (!row.cancelable && pendingCancelKey === row.key) {
    pendingCancelKey = "";
  }
  syncRowConfirmState(ctrl);
}

function createGroupController(group) {
  const card = document.createElement("article");
  card.className = "out-group";
  card.dataset.fileId = group.id;

  const head = document.createElement("div");
  head.className = "out-group-head";

  const nameEl = document.createElement("div");
  nameEl.className = "out-file-name";

  const metaEl = document.createElement("div");
  metaEl.className = "out-file-meta mono";

  head.append(nameEl, metaEl);

  const rowsWrap = document.createElement("div");
  rowsWrap.className = "out-rows";

  card.append(head, rowsWrap);
  return { el: card, nameEl, metaEl, rowsWrap, rows: new Map() };
}

function renderOutgoing(rawList, outCount, peerAddrMap) {
  const container = el("outgoing");
  const groups = normalizeOutgoing(rawList, peerAddrMap);
  const totalDeliveries = groups.reduce((acc, g) => acc + g.rows.length, 0);
  const badgeText = totalDeliveries > 0
    ? groups.length + " 个文件 · " + totalDeliveries + " 项投递"
    : (outCount > 0 ? outCount + " 项" : "0 项");
  setTextIfChanged(el("outgoingCount"), badgeText);

  const sig = JSON.stringify({ outCount, groups });
  if (sig === lastOutgoingSig && container.childNodes.length > 0) return;
  lastOutgoingSig = sig;

  if (!groups.length) {
    pendingCancelKey = "";
    outgoingGroups.clear();
    const empty = document.createElement("div");
    empty.className = "empty-box";
    empty.textContent = outCount > 0
      ? "当前发送箱共有 " + outCount + " 项待处理（后端暂未提供逐文件明细）。"
      : "暂无正在发送或等待投递的文件。截图或复制普通文件后，会在这里按文件与目标设备显示状态。";
    container.replaceChildren(empty);
    return;
  }

  // Remove empty placeholder if present
  for (const child of Array.from(container.children)) {
    if (child.classList.contains("empty-box")) child.remove();
  }

  const nextGroupIds = new Set(groups.map(g => g.id));
  for (const [id, gCtrl] of outgoingGroups.entries()) {
    if (!nextGroupIds.has(id)) {
      gCtrl.el.remove();
      outgoingGroups.delete(id);
    }
  }

  const aliveKeys = new Set();
  groups.forEach((group, gIdx) => {
    let gCtrl = outgoingGroups.get(group.id);
    if (!gCtrl) {
      gCtrl = createGroupController(group);
      outgoingGroups.set(group.id, gCtrl);
    }
    setTextIfChanged(gCtrl.nameEl, group.name);
    gCtrl.nameEl.title = group.name;
    const sizeText = group.total >= 0
      ? "总大小 " + formatBytes(group.total) + " · " + group.rows.length + " 台目标"
      : "总大小未知 · " + group.rows.length + " 台目标";
    setTextIfChanged(gCtrl.metaEl, sizeText);

    const nextRowKeys = new Set(group.rows.map(r => r.key));
    for (const [k, rCtrl] of gCtrl.rows.entries()) {
      if (!nextRowKeys.has(k)) {
        rCtrl.el.remove();
        gCtrl.rows.delete(k);
      }
    }

    group.rows.forEach((row, rIdx) => {
      aliveKeys.add(row.key);
      let rCtrl = gCtrl.rows.get(row.key);
      if (!rCtrl) {
        rCtrl = createRowController(row);
        gCtrl.rows.set(row.key, rCtrl);
      } else {
        updateRowController(rCtrl, row);
      }
      if (gCtrl.rowsWrap.children[rIdx] !== rCtrl.el) {
        gCtrl.rowsWrap.insertBefore(rCtrl.el, gCtrl.rowsWrap.children[rIdx] || null);
      }
    });

    if (container.children[gIdx] !== gCtrl.el) {
      container.insertBefore(gCtrl.el, container.children[gIdx] || null);
    }
  });

  if (pendingCancelKey && !aliveKeys.has(pendingCancelKey)) {
    pendingCancelKey = "";
  }
}

function renderNear(found) {
  const sig = JSON.stringify(found.map(f => [f.Pin, f.Address]));
  if (sig === lastNearSig && el("near").childNodes.length > 0) return;
  lastNearSig = sig;
  if (!found.length) {
    const span = document.createElement("small");
    span.textContent = "暂未发现附近设备";
    el("near").replaceChildren(span);
    return;
  }
  el("near").replaceChildren(
    ...found.map(x => makeButton(x.Address + " · " + x.Pin.slice(0, 12) + "…", () => fill(x.Pin, x.Address), "btn-subtle"))
  );
}

function renderPeers(peers) {
  setTextIfChanged(el("peersCount"), peers.length + " 台");
  const sig = JSON.stringify(peers);
  if (sig === lastPeersSig && el("peers").childNodes.length > 0) return;
  lastPeersSig = sig;
  if (!peers.length) {
    const empty = document.createElement("div");
    empty.className = "empty-box";
    empty.textContent = "尚未授权任何设备，不会发送文件。";
    el("peers").replaceChildren(empty);
    return;
  }
  el("peers").replaceChildren(
    ...peers.map(x => {
      const card = document.createElement("div");
      card.className = "peer-card";
      const head = document.createElement("div");
      head.className = "peer-head";
      const meta = document.createElement("div");
      meta.className = "peer-meta";
      meta.textContent = x.Mode + " · " + (x.Address || "等待对端连入") + " · " + (x.Keyed ? "有密钥" : "仅指纹");
      const revokeBtn = makeButton("撤销", () => command("revoke", { Pin: x.Pin }), "btn-subtle");
      head.append(meta, revokeBtn);
      const pinEl = document.createElement("div");
      pinEl.className = "peer-pin mono";
      pinEl.textContent = x.Pin;
      const stEl = document.createElement("div");
      stEl.className = "peer-status";
      stEl.textContent = x.Status || "等待同步";
      card.append(head, pinEl, stEl);
      return card;
    })
  );
}

function renderInbox(items) {
  setTextIfChanged(el("inboxCount"), items.length + " 项");
  const sig = JSON.stringify(items);
  if (sig === lastInboxSig && el("inbox").childNodes.length > 0) return;
  lastInboxSig = sig;
  if (!items.length) {
    const li = document.createElement("li");
    li.className = "inbox-empty";
    li.textContent = "还没有收到文件";
    el("inbox").replaceChildren(li);
    return;
  }
  el("inbox").replaceChildren(
    ...items.map(x => {
      const li = document.createElement("li");
      const info = document.createElement("div");
      info.className = "inbox-info";
      const name = document.createElement("div");
      name.className = "inbox-name";
      name.textContent = x.Name;
      name.title = x.Name;
      const sz = document.createElement("div");
      sz.className = "inbox-size mono";
      sz.textContent = formatBytes(x.Size) + " · " + x.Size + " B";
      info.append(name, sz);
      const a = document.createElement("a");
      a.className = "inbox-action";
      a.textContent = native ? "系统分享 / 导出" : "下载";
      a.href = native ? "sg-export:" + x.ID : "download/" + x.ID;
      li.append(info, a);
      return li;
    })
  );
}

async function refresh() {
  try {
    const r = await fetch("state");
    if (!r.ok) throw Error("共享面板已关闭");
    const s = await r.json();

    enabled = Boolean(s.On);
    stopPending = Boolean(s.StopPending);

    const powerBtn = el("power");
    setTextIfChanged(powerBtn, stopPending ? "重试保存关闭" : enabled ? "关闭共享" : "开启共享");
    powerBtn.className = enabled ? "" : "btn-primary";

    const outCount = typeof s.Out === "number" ? s.Out : 0;
    const statusText = (stopPending ? "网络已停止 · 关闭尚未保存" : enabled ? "开启中" : "已关闭")
      + " · 发送箱 " + outCount + " 项"
      + (s.Warning ? " · " + s.Warning : "")
      + (s.Notice ? " · " + s.Notice : "");
    const statusEl = el("status");
    setTextIfChanged(statusEl, statusText);
    statusEl.dataset.state = stopPending ? "pending" : enabled ? "on" : "off";

    setTextIfChanged(el("mine"), s.Pin || "");
    const addrs = Array.isArray(s.Addresses) ? s.Addresses : [];
    setTextIfChanged(el("addresses"), addrs.length ? "本机地址：" + addrs.join(" / ") : "");
    el("pair").hidden = !enabled;

    const found = Array.isArray(s.Found) ? s.Found : [];
    const peers = Array.isArray(s.Peers) ? s.Peers : [];
    const items = Array.isArray(s.Items) ? s.Items : [];
    const outgoing = Array.isArray(s.Outgoing) ? s.Outgoing : [];

    const peerAddrMap = new Map();
    for (const p of peers) {
      if (p && p.Pin) peerAddrMap.set(p.Pin, p.Address || "");
    }

    renderOutgoing(outgoing, outCount, peerAddrMap);
    renderNear(found);
    renderPeers(peers);
    renderInbox(items);
  } catch (e) {
    el("error").textContent = "无法读取共享状态：" + e.message;
  }
}

el("power").onclick = () => {
  if (enabled) {
    el("key").type = "password";
    el("key").value = "";
    el("permit").value = "";
    unconfirm();
  }
  return command(enabled || stopPending ? "off" : "on");
};

el("mode").onchange = () => {
  el("relaytools").hidden = el("mode").value !== "relay";
  el("permit").value = "";
  unconfirm();
};

el("derive").onclick = async () => {
  try {
    el("permit").value = await control("permit", { Key: el("key").value.trim() });
    el("error").textContent = "";
  } catch (e) {
    el("error").textContent = e.message;
  }
};

el("key").oninput = () => {
  el("permit").value = "";
};

el("generate").onclick = () => {
  unconfirm();
  el("permit").value = "";
  const a = crypto.getRandomValues(new Uint8Array(32));
  el("key").type = "text";
  el("key").value = Array.from(a, x => x.toString(16).padStart(2, "0")).join("");
};

el("approve").onclick = async () => {
  const peer = peerForm();
  if (!el("checked").checked || confirmed !== JSON.stringify(peer)) {
    unconfirm();
    el("error").textContent = "请先核对另一台设备显示的完整指纹";
    return;
  }
  if (await command("approve", peer)) {
    el("permit").value = "";
    el("key").value = "";
    el("key").type = "password";
    unconfirm();
  }
};

refresh();
setInterval(() => {
  if (!document.hidden) refresh();
}, 3000);
