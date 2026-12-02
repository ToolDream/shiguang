import AppKit
import Darwin
import Foundation

private enum MacTheme {
    static let pageBg = NSColor(srgbRed: 0.980, green: 0.988, blue: 0.992, alpha: 1)
    static let cardBg = NSColor.white
    static let softBg = NSColor(srgbRed: 0.945, green: 0.961, blue: 0.973, alpha: 1)
    static let accent = NSColor(srgbRed: 0.133, green: 0.431, blue: 0.706, alpha: 1)
    static let ink = NSColor(srgbRed: 0.090, green: 0.149, blue: 0.208, alpha: 1)
    static let inkSub = NSColor(srgbRed: 0.322, green: 0.396, blue: 0.475, alpha: 1)
    static let inkMuted = NSColor(srgbRed: 0.408, green: 0.486, blue: 0.549, alpha: 1)
    static let divider = NSColor(srgbRed: 0.875, green: 0.902, blue: 0.922, alpha: 1)
    static let green = NSColor(srgbRed: 0.090, green: 0.463, blue: 0.325, alpha: 1)
    static let warn = NSColor(srgbRed: 0.706, green: 0.325, blue: 0.035, alpha: 1)
    static let danger = NSColor(srgbRed: 0.769, green: 0.243, blue: 0.243, alpha: 1)
    static let dotOff = NSColor(srgbRed: 0.580, green: 0.639, blue: 0.722, alpha: 1)
}

private final class FlippedView: NSView {
    override var isFlipped: Bool { true }
}

private final class ActionButton: NSButton {
    private let handler: () -> Void
    init(title: String, handler: @escaping () -> Void) {
        self.handler = handler
        super.init(frame: .zero)
        self.title = title
        self.bezelStyle = .rounded
        self.target = self
        self.action = #selector(fire)
    }
    required init?(coder: NSCoder) { fatalError() }
    @objc private func fire() { handler() }
}

final class TransferWindowController: NSWindowController, NSWindowDelegate, NSTextFieldDelegate {
    private var pollTimer: Timer?
    private var latestState: TransferState?
    private var showingDevices = false
    private var expandedFileID: String?
    private var transientNotice = ""
    private var confirmedSig = ""

    private let rootContainer = NSView()
    private let transferContainer = NSView()
    private let devicesContainer = NSView()

    // Transfer view widgets
    private let statusDot = NSView()
    private let statusFactLabel = NSTextField(labelWithString: "正在读取共享状态")
    private let quickOnButton = NSButton(title: "开启共享", target: nil, action: nil)
    private let noticeBanner = NSTextField(wrappingLabelWithString: "")
    private let feedStack = NSStackView()

    // Devices view widgets
    private let devicesStateLabel = NSTextField(labelWithString: "共享未开启")
    private let devicesPowerButton = NSButton(title: "开启共享", target: nil, action: nil)
    private let devicesErrorLabel = NSTextField(wrappingLabelWithString: "")
    private let localPinLabel = NSTextField(wrappingLabelWithString: "")
    private let localAddrLabel = NSTextField(wrappingLabelWithString: "")
    private let peersStack = NSStackView()
    private let pairBox = NSBox()
    private let foundStack = NSStackView()
    private let modePopup = NSPopUpButton()
    private let addrField = NSTextField()
    private let pinField = NSTextField()
    private let verifyPreview = NSTextField(wrappingLabelWithString: "请填写完整的 64 位小写十六进制指纹")
    private let verifyCheck = NSButton(checkboxWithTitle: "我已在对方设备上核对完整 64 位指纹", target: nil, action: nil)
    private let keyField = NSSecureTextField()
    private let keyPlainField = NSTextField()
    private var keyVisible = false
    private let relayBox = NSStackView()
    private var permitVersion = 0
    private let permitField = NSTextField()

    init() {
        let win = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 780, height: 520),
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        super.init(window: win)
        win.title = "拾光 · 传输"
        win.isReleasedWhenClosed = false
        win.minSize = NSSize(width: 620, height: 420)
        win.backgroundColor = MacTheme.pageBg
        win.delegate = self

        rootContainer.translatesAutoresizingMaskIntoConstraints = false
        win.contentView = rootContainer

        buildTransferView()
        buildDevicesView()
        showScreen(devices: false)
        win.center()
    }

    required init?(coder: NSCoder) { fatalError() }

    func presentTransfer() {
        showScreen(devices: false)
        NSApp.activate(ignoringOtherApps: true)
        showWindow(nil)
        window?.makeKeyAndOrderFront(nil)
        startPolling()
        refreshState()
    }

    func windowWillClose(_ notification: Notification) {
        clearSensitiveFields()
        pollTimer?.invalidate()
        pollTimer = nil
    }

    private func startPolling() {
        pollTimer?.invalidate()
        let t = Timer(timeInterval: 1.5, repeats: true) { [weak self] _ in
            self?.refreshState()
        }
        pollTimer = t
        RunLoop.main.add(t, forMode: .common)
    }

    private func showScreen(devices: Bool) {
        if !devices { clearSensitiveFields() }
        showingDevices = devices
        transferContainer.isHidden = devices
        devicesContainer.isHidden = !devices
        window?.title = devices ? "拾光 · 我的设备" : "拾光 · 传输"
        refreshState()
    }

    private func buildTransferView() {
        transferContainer.translatesAutoresizingMaskIntoConstraints = false
        rootContainer.addSubview(transferContainer)
        NSLayoutConstraint.activate([
            transferContainer.topAnchor.constraint(equalTo: rootContainer.topAnchor),
            transferContainer.leadingAnchor.constraint(equalTo: rootContainer.leadingAnchor),
            transferContainer.trailingAnchor.constraint(equalTo: rootContainer.trailingAnchor),
            transferContainer.bottomAnchor.constraint(equalTo: rootContainer.bottomAnchor)
        ])

        let header = NSStackView()
        header.orientation = .horizontal
        header.alignment = .centerY
        header.translatesAutoresizingMaskIntoConstraints = false
        transferContainer.addSubview(header)

        let title = NSTextField(labelWithString: "传输")
        title.font = .systemFont(ofSize: 28, weight: .bold)
        title.textColor = MacTheme.ink
        header.addArrangedSubview(title)

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        header.addArrangedSubview(spacer)

        let devicesBtn = NSButton(title: "我的设备 ›", target: self, action: #selector(openDevices))
        devicesBtn.bezelStyle = .rounded
        header.addArrangedSubview(devicesBtn)

        let statusRow = NSStackView()
        statusRow.orientation = .horizontal
        statusRow.alignment = .centerY
        statusRow.spacing = 8
        statusRow.translatesAutoresizingMaskIntoConstraints = false
        transferContainer.addSubview(statusRow)

        statusDot.wantsLayer = true
        statusDot.layer?.cornerRadius = 4
        statusDot.layer?.backgroundColor = MacTheme.dotOff.cgColor
        statusDot.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            statusDot.widthAnchor.constraint(equalToConstant: 8),
            statusDot.heightAnchor.constraint(equalToConstant: 8)
        ])
        statusRow.addArrangedSubview(statusDot)

        statusFactLabel.font = .systemFont(ofSize: 13)
        statusFactLabel.textColor = MacTheme.inkSub
        statusRow.addArrangedSubview(statusFactLabel)

        quickOnButton.target = self
        quickOnButton.action = #selector(quickEnable)
        quickOnButton.bezelStyle = .rounded
        quickOnButton.isHidden = true
        statusRow.addArrangedSubview(quickOnButton)

        noticeBanner.font = .systemFont(ofSize: 12)
        noticeBanner.textColor = MacTheme.inkSub
        noticeBanner.isHidden = true
        noticeBanner.translatesAutoresizingMaskIntoConstraints = false
        transferContainer.addSubview(noticeBanner)

        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.translatesAutoresizingMaskIntoConstraints = false
        transferContainer.addSubview(scroll)

        let docView = FlippedView()
        docView.translatesAutoresizingMaskIntoConstraints = false
        feedStack.orientation = .vertical
        feedStack.alignment = .leading
        feedStack.spacing = 0
        feedStack.translatesAutoresizingMaskIntoConstraints = false
        docView.addSubview(feedStack)
        scroll.documentView = docView

        NSLayoutConstraint.activate([
            header.topAnchor.constraint(equalTo: transferContainer.topAnchor, constant: 22),
            header.leadingAnchor.constraint(equalTo: transferContainer.leadingAnchor, constant: 28),
            header.trailingAnchor.constraint(equalTo: transferContainer.trailingAnchor, constant: -28),

            statusRow.topAnchor.constraint(equalTo: header.bottomAnchor, constant: 10),
            statusRow.leadingAnchor.constraint(equalTo: header.leadingAnchor),
            statusRow.trailingAnchor.constraint(lessThanOrEqualTo: header.trailingAnchor),

            noticeBanner.topAnchor.constraint(equalTo: statusRow.bottomAnchor, constant: 8),
            noticeBanner.leadingAnchor.constraint(equalTo: header.leadingAnchor),
            noticeBanner.trailingAnchor.constraint(equalTo: header.trailingAnchor),

            scroll.topAnchor.constraint(equalTo: noticeBanner.bottomAnchor, constant: 12),
            scroll.leadingAnchor.constraint(equalTo: transferContainer.leadingAnchor, constant: 28),
            scroll.trailingAnchor.constraint(equalTo: transferContainer.trailingAnchor, constant: -28),
            scroll.bottomAnchor.constraint(equalTo: transferContainer.bottomAnchor, constant: -20),

            docView.topAnchor.constraint(equalTo: scroll.contentView.topAnchor),
            docView.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor),
            docView.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor),
            docView.widthAnchor.constraint(equalTo: scroll.widthAnchor),

            feedStack.topAnchor.constraint(equalTo: docView.topAnchor),
            feedStack.leadingAnchor.constraint(equalTo: docView.leadingAnchor),
            feedStack.trailingAnchor.constraint(equalTo: docView.trailingAnchor),
            feedStack.bottomAnchor.constraint(equalTo: docView.bottomAnchor)
        ])
    }

    private func buildDevicesView() {
        devicesContainer.translatesAutoresizingMaskIntoConstraints = false
        rootContainer.addSubview(devicesContainer)
        NSLayoutConstraint.activate([
            devicesContainer.topAnchor.constraint(equalTo: rootContainer.topAnchor),
            devicesContainer.leadingAnchor.constraint(equalTo: rootContainer.leadingAnchor),
            devicesContainer.trailingAnchor.constraint(equalTo: rootContainer.trailingAnchor),
            devicesContainer.bottomAnchor.constraint(equalTo: rootContainer.bottomAnchor)
        ])

        let topBar = NSStackView()
        topBar.orientation = .horizontal
        topBar.alignment = .centerY
        topBar.spacing = 12
        topBar.translatesAutoresizingMaskIntoConstraints = false
        devicesContainer.addSubview(topBar)

        let backBtn = NSButton(title: "‹ 传输", target: self, action: #selector(backToTransfer))
        backBtn.bezelStyle = .rounded
        topBar.addArrangedSubview(backBtn)

        let heading = NSTextField(labelWithString: "我的设备")
        heading.font = .systemFont(ofSize: 22, weight: .bold)
        heading.textColor = MacTheme.ink
        topBar.addArrangedSubview(heading)

        let topSpacer = NSView()
        topSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        topBar.addArrangedSubview(topSpacer)

        devicesStateLabel.font = .systemFont(ofSize: 13, weight: .medium)
        devicesStateLabel.textColor = MacTheme.inkSub
        topBar.addArrangedSubview(devicesStateLabel)

        devicesPowerButton.target = self
        devicesPowerButton.action = #selector(toggleSharing)
        devicesPowerButton.bezelStyle = .rounded
        topBar.addArrangedSubview(devicesPowerButton)

        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.drawsBackground = false
        scroll.translatesAutoresizingMaskIntoConstraints = false
        devicesContainer.addSubview(scroll)

        let doc = FlippedView()
        doc.translatesAutoresizingMaskIntoConstraints = false
        let content = NSStackView()
        content.orientation = .vertical
        content.alignment = .leading
        content.spacing = 14
        content.translatesAutoresizingMaskIntoConstraints = false
        doc.addSubview(content)
        scroll.documentView = doc

        devicesErrorLabel.font = .systemFont(ofSize: 12)
        devicesErrorLabel.textColor = MacTheme.danger
        devicesErrorLabel.isHidden = true
        content.addArrangedSubview(devicesErrorLabel)

        // Local identity card
        let localBox = makeCardBox(title: "本机设备指纹与地址")
        let localStack = NSStackView()
        localStack.orientation = .vertical
        localStack.alignment = .leading
        localStack.spacing = 6
        localPinLabel.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        localPinLabel.isSelectable = true
        localStack.addArrangedSubview(localPinLabel)
        let copyPinBtn = NSButton(title: "复制本机指纹", target: self, action: #selector(copyLocalPin))
        copyPinBtn.bezelStyle = .rounded
        localStack.addArrangedSubview(copyPinBtn)
        localAddrLabel.font = .systemFont(ofSize: 12)
        localAddrLabel.textColor = MacTheme.inkMuted
        localAddrLabel.isSelectable = true
        localStack.addArrangedSubview(localAddrLabel)
        localBox.contentView = localStack
        content.addArrangedSubview(localBox)
        localBox.widthAnchor.constraint(equalTo: content.widthAnchor).isActive = true

        // Approved peers card
        let peersBox = makeCardBox(title: "已批准设备")
        peersStack.orientation = .vertical
        peersStack.alignment = .leading
        peersStack.spacing = 8
        peersBox.contentView = peersStack
        content.addArrangedSubview(peersBox)
        peersBox.widthAnchor.constraint(equalTo: content.widthAnchor).isActive = true

        // Pair card
        pairBox.title = "添加或更新设备"
        pairBox.boxType = .primary
        pairBox.contentViewMargins = NSSize(width: 14, height: 12)
        let pairStack = NSStackView()
        pairStack.orientation = .vertical
        pairStack.alignment = .leading
        pairStack.spacing = 8

        let foundHint = NSTextField(labelWithString: "附近局域网设备（点选填入地址与指纹）")
        foundHint.font = .systemFont(ofSize: 12)
        foundHint.textColor = MacTheme.inkMuted
        pairStack.addArrangedSubview(foundHint)
        foundStack.orientation = .vertical
        foundStack.alignment = .leading
        foundStack.spacing = 6
        pairStack.addArrangedSubview(foundStack)

        modePopup.addItems(withTitles: ["同一局域网", "公网直连", "自建中继"])
        modePopup.target = self
        modePopup.action = #selector(modeChanged)
        pairStack.addArrangedSubview(labeledRow("连接方式", modePopup))

        addrField.placeholderString = "对端或中继地址（例如 192.168.1.20:43751，公网被连方可留空）"
        addrField.delegate = self
        pairStack.addArrangedSubview(labeledRow("地址", addrField))

        pinField.placeholderString = "对方 64 位小写十六进制指纹"
        pinField.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        pinField.delegate = self
        pairStack.addArrangedSubview(labeledRow("对方指纹", pinField))

        verifyPreview.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        verifyPreview.textColor = MacTheme.inkSub
        pairStack.addArrangedSubview(verifyPreview)

        verifyCheck.target = self
        verifyCheck.action = #selector(verifyCheckChanged)
        pairStack.addArrangedSubview(verifyCheck)

        keyField.placeholderString = "共享密钥（局域网可选，公网/中继必填 64 位小写十六进制）"
        keyField.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        keyField.delegate = self
        keyPlainField.placeholderString = keyField.placeholderString
        keyPlainField.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        keyPlainField.delegate = self
        keyPlainField.isHidden = true

        let keyRow = NSStackView()
        keyRow.orientation = .horizontal
        keyRow.spacing = 8
        keyRow.addArrangedSubview(keyField)
        keyRow.addArrangedSubview(keyPlainField)
        let genBtn = NSButton(title: "生成 256 位密钥", target: self, action: #selector(generateKey))
        genBtn.bezelStyle = .rounded
        let visBtn = NSButton(title: "显示/隐藏", target: self, action: #selector(toggleKeyVisibility))
        visBtn.bezelStyle = .rounded
        keyRow.addArrangedSubview(genBtn)
        keyRow.addArrangedSubview(visBtn)
        pairStack.addArrangedSubview(labeledRow("共享密钥", keyRow))

        relayBox.orientation = .vertical
        relayBox.alignment = .leading
        relayBox.spacing = 6
        relayBox.isHidden = true
        let permitRow = NSStackView()
        permitRow.orientation = .horizontal
        permitRow.spacing = 8
        let deriveBtn = NSButton(title: "派生中继准入值", target: self, action: #selector(derivePermit))
        deriveBtn.bezelStyle = .rounded
        let copyPermitBtn = NSButton(title: "复制准入值", target: self, action: #selector(copyPermit))
        copyPermitBtn.bezelStyle = .rounded
        permitRow.addArrangedSubview(deriveBtn)
        permitRow.addArrangedSubview(copyPermitBtn)
        relayBox.addArrangedSubview(permitRow)
        permitField.isEditable = false
        permitField.isSelectable = true
        permitField.placeholderString = "派生的中继准入值（交给自建中继，勿泄露共享密钥）"
        permitField.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        relayBox.addArrangedSubview(permitField)
        pairStack.addArrangedSubview(relayBox)

        let approveBtn = NSButton(title: "批准此设备", target: self, action: #selector(submitApprove))
        approveBtn.bezelStyle = .rounded
        approveBtn.keyEquivalent = "\r"
        pairStack.addArrangedSubview(approveBtn)

        pairBox.contentView = pairStack
        pairBox.isHidden = true
        content.addArrangedSubview(pairBox)
        pairBox.widthAnchor.constraint(equalTo: content.widthAnchor).isActive = true

        NSLayoutConstraint.activate([
            topBar.topAnchor.constraint(equalTo: devicesContainer.topAnchor, constant: 18),
            topBar.leadingAnchor.constraint(equalTo: devicesContainer.leadingAnchor, constant: 24),
            topBar.trailingAnchor.constraint(equalTo: devicesContainer.trailingAnchor, constant: -24),

            scroll.topAnchor.constraint(equalTo: topBar.bottomAnchor, constant: 14),
            scroll.leadingAnchor.constraint(equalTo: devicesContainer.leadingAnchor, constant: 24),
            scroll.trailingAnchor.constraint(equalTo: devicesContainer.trailingAnchor, constant: -24),
            scroll.bottomAnchor.constraint(equalTo: devicesContainer.bottomAnchor, constant: -20),

            doc.topAnchor.constraint(equalTo: scroll.contentView.topAnchor),
            doc.leadingAnchor.constraint(equalTo: scroll.contentView.leadingAnchor),
            doc.trailingAnchor.constraint(equalTo: scroll.contentView.trailingAnchor),
            doc.widthAnchor.constraint(equalTo: scroll.widthAnchor),

            content.topAnchor.constraint(equalTo: doc.topAnchor),
            content.leadingAnchor.constraint(equalTo: doc.leadingAnchor),
            content.trailingAnchor.constraint(equalTo: doc.trailingAnchor),
            content.bottomAnchor.constraint(equalTo: doc.bottomAnchor)
        ])
    }

    private var stateVersion = 0
    private func refreshState() {
        stateVersion += 1
        let version = stateVersion
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let state = TransferBridge.readState() else { return }
            DispatchQueue.main.async { if self?.stateVersion == version { self?.apply(state: state) } }
        }
    }

    private func apply(state: TransferState) {
        let changed = state != latestState
        latestState = state
        statusDot.layer?.backgroundColor = (state.StopPending ? MacTheme.warn
            : (state.On ? MacTheme.green : MacTheme.dotOff)).cgColor
        statusFactLabel.stringValue = TransferModel.connectionFact(state)
        quickOnButton.isHidden = state.On || state.StopPending

        let banners = [state.Warning, state.Notice, transientNotice].filter { !$0.isEmpty }
        noticeBanner.stringValue = banners.joined(separator: "\n")
        noticeBanner.isHidden = banners.isEmpty

        if changed { renderFeed(state) }

        devicesStateLabel.stringValue = state.On ? "共享已开启" : "共享未开启"
        devicesPowerButton.title = state.On ? "关闭共享" : "开启共享"
        localPinLabel.stringValue = state.Pin.isEmpty ? "正在初始化…" : TransferModel.pinGroups(state.Pin)
        localAddrLabel.stringValue = state.addressesList.isEmpty
            ? "当前无可用本机局域网地址"
            : "本机地址：" + state.addressesList.joined(separator: " / ")
        pairBox.isHidden = !state.On
        renderPeers(state.peersList)
        renderFound(state.foundList)
    }

    private func renderFeed(_ state: TransferState) {
        feedStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        let feed = TransferModel.buildFeed(state)
        if feed.isEmpty {
            let box = NSStackView()
            box.orientation = .vertical
            box.alignment = .leading
            box.spacing = 6
            let t = NSTextField(labelWithString: state.On ? "暂无近期传输" : "共享未开启")
            t.font = .systemFont(ofSize: 16, weight: .semibold)
            t.textColor = MacTheme.ink
            let d = NSTextField(wrappingLabelWithString: state.On
                ? (state.peersList.isEmpty
                    ? "请点右上角“我的设备”完成双端配对。"
                    : "完成区域截图的复制/另存，或在访达复制普通文件后，会在此按文件显示收发记录。")
                : "开启共享并完成双端配对后，截图或复制的文件会自动投递给已就绪设备。")
            d.font = .systemFont(ofSize: 13)
            d.textColor = MacTheme.inkMuted
            box.addArrangedSubview(t)
            box.addArrangedSubview(d)
            if !state.On {
                let btn = ActionButton(title: "前往我的设备") { [weak self] in self?.showScreen(devices: true) }
                box.addArrangedSubview(btn)
            }
            feedStack.addArrangedSubview(box)
            return
        }

        let now = Date()
        var currentDate = ""
        for entry in feed {
            let group = TransferModel.formatDateGroup(entry.created, now: now)
            if !group.isEmpty && group != currentDate {
                currentDate = group
                let lbl = NSTextField(labelWithString: group)
                lbl.font = .systemFont(ofSize: 12, weight: .medium)
                lbl.textColor = MacTheme.inkMuted
                feedStack.addArrangedSubview(lbl)
                feedStack.setCustomSpacing(8, after: lbl)
            }
            let row = makeFeedRow(entry)
            feedStack.addArrangedSubview(row)
            row.widthAnchor.constraint(equalTo: feedStack.widthAnchor).isActive = true

            if case .outgoing(let g) = entry, expandedFileID == g.fileID {
                let drawer = makeDestinationsDrawer(g)
                feedStack.addArrangedSubview(drawer)
                drawer.widthAnchor.constraint(equalTo: feedStack.widthAnchor).isActive = true
            }
            let div = NSBox()
            div.boxType = .separator
            feedStack.addArrangedSubview(div)
            div.widthAnchor.constraint(equalTo: feedStack.widthAnchor).isActive = true
        }
    }

    private func makeFeedRow(_ entry: FeedEntry) -> NSView {
        let row = NSStackView()
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 12
        row.edgeInsets = NSEdgeInsets(top: 10, left: 0, bottom: 10, right: 0)

        let badge = NSTextField(labelWithString: categoryBadge(TransferModel.fileCategory(entry.name)))
        badge.font = .systemFont(ofSize: 11, weight: .semibold)
        badge.alignment = .center
        badge.wantsLayer = true
        badge.layer?.cornerRadius = 8
        badge.layer?.backgroundColor = MacTheme.softBg.cgColor
        badge.textColor = MacTheme.accent
        badge.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            badge.widthAnchor.constraint(equalToConstant: 44),
            badge.heightAnchor.constraint(equalToConstant: 36)
        ])
        row.addArrangedSubview(badge)
        TransferBridge.thumbnail(entry) { [weak badge] image in
            guard let badge = badge else { return }
            let preview = NSImageView(frame: badge.bounds)
            preview.image = NSImage(cgImage: image, size: .zero)
            preview.imageScaling = .scaleProportionallyUpOrDown
            preview.autoresizingMask = [.width, .height]
            badge.stringValue = ""
            badge.addSubview(preview)
        }

        let left = NSStackView()
        left.orientation = .vertical
        left.alignment = .leading
        left.spacing = 3

        let select: () -> Void = { [weak self] in
            guard let self = self else { return }
            switch entry {
            case .inbox(let item): self.exportInbox(item)
            case .outgoing(let group):
                self.expandedFileID = self.expandedFileID == group.fileID ? nil : group.fileID
                if let state = self.latestState { self.renderFeed(state) }
            }
        }
        let name = ActionButton(title: entry.name, handler: select)
        name.isBordered = false
        name.alignment = .left
        name.font = .systemFont(ofSize: 15, weight: .semibold)
        name.cell?.lineBreakMode = .byTruncatingMiddle
        left.addArrangedSubview(name)

        let sub = NSTextField(labelWithString: "")
        sub.font = .systemFont(ofSize: 12)
        sub.textColor = MacTheme.inkSub
        switch entry {
        case .inbox(let item):
            sub.stringValue = TransferModel.inboxSubtitle(item)
        case .outgoing(let group):
            sub.stringValue = TransferModel.outgoingSubtitle(group)
        }
        left.addArrangedSubview(sub)
        row.addArrangedSubview(left)

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        row.addArrangedSubview(spacer)

        switch entry {
        case .inbox(let item):
            let clock = TransferModel.formatClock(item.Created ?? 0)
            if !clock.isEmpty {
                let t = NSTextField(labelWithString: clock)
                t.font = .systemFont(ofSize: 12)
                t.textColor = MacTheme.inkMuted
                row.addArrangedSubview(t)
            }
            let saveBtn = ActionButton(title: "保存…", handler: select)
            row.addArrangedSubview(saveBtn)
        case .outgoing(let group):
            let rightCol = NSStackView()
            rightCol.orientation = .vertical
            rightCol.alignment = .trailing
            rightCol.spacing = 4
            if let active = TransferModel.activeProgressRow(group),
               let frac = TransferModel.progressFraction(sent: active.Sent, total: active.Total) {
                let pText = NSTextField(labelWithString: TransferModel.progressText(sent: active.Sent, total: active.Total))
                pText.font = .systemFont(ofSize: 12, weight: .medium)
                pText.textColor = MacTheme.accent
                rightCol.addArrangedSubview(pText)
                let bar = NSProgressIndicator()
                bar.isIndeterminate = false
                bar.minValue = 0
                bar.maxValue = 1
                bar.doubleValue = frac
                bar.style = .bar
                bar.translatesAutoresizingMaskIntoConstraints = false
                bar.widthAnchor.constraint(equalToConstant: 150).isActive = true
                rightCol.addArrangedSubview(bar)
            } else {
                let clock = TransferModel.formatClock(group.created)
                if !clock.isEmpty {
                    let t = NSTextField(labelWithString: clock)
                    t.font = .systemFont(ofSize: 12)
                    t.textColor = MacTheme.inkMuted
                    rightCol.addArrangedSubview(t)
                }
            }
            let isExpanded = expandedFileID == group.fileID
            let toggleBtn = ActionButton(title: isExpanded ? "收起去向" : "查看去向 ›", handler: select)
            rightCol.addArrangedSubview(toggleBtn)
            row.addArrangedSubview(rightCol)
        }
        return row
    }

    private func makeDestinationsDrawer(_ group: OutgoingGroup) -> NSView {
        let box = NSBox()
        box.title = "发送去向 · \(group.name)"
        box.contentViewMargins = NSSize(width: 14, height: 10)
        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 8

        for row in group.rows {
            let line = NSStackView()
            line.orientation = .horizontal
            line.alignment = .centerY
            line.spacing = 10

            let info = NSStackView()
            info.orientation = .vertical
            info.alignment = .leading
            info.spacing = 3

            let dev = NSTextField(labelWithString: row.Device)
            dev.font = .systemFont(ofSize: 13, weight: .semibold)
            dev.textColor = MacTheme.ink
            info.addArrangedSubview(dev)

            let detail = NSTextField(labelWithString: TransferModel.rowDetail(row))
            detail.font = .systemFont(ofSize: 12)
            switch row.Status {
            case "sending": detail.textColor = MacTheme.accent
            case "confirming", "unavailable": detail.textColor = MacTheme.warn
            case "error": detail.textColor = MacTheme.danger
            case "received": detail.textColor = MacTheme.green
            default: detail.textColor = MacTheme.inkSub
            }
            info.addArrangedSubview(detail)

            if (row.Status == "sending" || row.Status == "confirming"),
               let frac = TransferModel.progressFraction(sent: row.Sent, total: row.Total) {
                let bar = NSProgressIndicator()
                bar.isIndeterminate = false
                bar.minValue = 0
                bar.maxValue = 1
                bar.doubleValue = frac
                bar.style = .bar
                bar.translatesAutoresizingMaskIntoConstraints = false
                bar.widthAnchor.constraint(equalToConstant: 220).isActive = true
                info.addArrangedSubview(bar)
            }
            line.addArrangedSubview(info)

            let sp = NSView()
            sp.setContentHuggingPriority(.defaultLow, for: .horizontal)
            line.addArrangedSubview(sp)

            if row.Cancelable {
                let stopBtn = ActionButton(title: "停止") { [weak self] in self?.confirmStop(row) }
                line.addArrangedSubview(stopBtn)
            }
            stack.addArrangedSubview(line)
            line.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
        }

        let note = NSTextField(labelWithString: "停止发送不会撤回对方已收到的文件。")
        note.font = .systemFont(ofSize: 11)
        note.textColor = MacTheme.inkMuted
        stack.addArrangedSubview(note)

        box.contentView = stack
        return box
    }

    private func confirmStop(_ row: DeliveryRow) {
        let a = NSAlert()
        a.messageText = "停止发往此设备？"
        a.informativeText = "仅停止向「\(row.Device)」发送「\(row.Name)」，不影响其他文件或设备，也无法撤回对方已收到的文件。"
        a.addButton(withTitle: "确认停止")
        a.addButton(withTitle: "暂不停止")
        if a.runModal() == .alertFirstButtonReturn {
            runControl(TransferModel.cancelDeliveryJSON(itemID: row.ID, pin: row.Pin)) { [weak self] reply in
                self?.transientNotice = reply.ok ? "已停止向该设备投递" : (reply.error ?? "取消失败")
                if let s = self?.latestState { self?.apply(state: s) }
            }
        }
    }

    private func exportInbox(_ item: InboxItem) {
        guard let ptr = item.ID.withCString({ SGExport($0) }) else {
            transientNotice = "文件不可用或已过期"
            refreshState()
            return
        }
        defer { SGFree(ptr) }
        let srcPath = String(cString: ptr)
        let panel = NSSavePanel()
        panel.nameFieldStringValue = item.Name
        guard panel.runModal() == .OK, let dest = panel.url else { return }
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let outcome: String
            let inFd = open(srcPath, O_RDONLY | O_NOFOLLOW)
            if inFd < 0 {
                outcome = "无法打开收件箱文件"
            } else {
                defer { Darwin.close(inFd) }
                let outFd = open(dest.path, O_WRONLY | O_CREAT | O_EXCL, 0o600)
                if outFd < 0 {
                    outcome = "目标文件已存在或无法创建，未覆盖已有文件。"
                } else {
                    var failed = false
                    var buf = [UInt8](repeating: 0, count: 65536)
                    while true {
                        let n = buf.withUnsafeMutableBytes { read(inFd, $0.baseAddress, $0.count) }
                        if n == 0 { break }
                        if n < 0 { failed = true; break }
                        var off = 0
                        while off < n {
                            let w = buf.withUnsafeBytes { write(outFd, $0.baseAddress!.advanced(by: off), n - off) }
                            if w <= 0 { failed = true; break }
                            off += w
                        }
                        if failed { break }
                    }
                    if !failed && fsync(outFd) != 0 { failed = true }
                    if Darwin.close(outFd) != 0 { failed = true }
                    if failed {
                        unlink(dest.path)
                        outcome = "保存未完成，已清理不完整目标。"
                    } else {
                        outcome = "已保存到：\(dest.lastPathComponent)"
                    }
                }
            }
            DispatchQueue.main.async {
                self?.transientNotice = outcome
                self?.refreshState()
            }
        }
    }

    private func renderPeers(_ peers: [PeerInfo]) {
        peersStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        if peers.isEmpty {
            let empty = NSTextField(labelWithString: "尚未批准任何设备，不会发送文件。")
            empty.font = .systemFont(ofSize: 12)
            empty.textColor = MacTheme.inkMuted
            peersStack.addArrangedSubview(empty)
            return
        }
        for p in peers {
            let row = NSStackView()
            row.orientation = .horizontal
            row.alignment = .centerY
            row.spacing = 10

            let col = NSStackView()
            col.orientation = .vertical
            col.alignment = .leading
            col.spacing = 2
            let meta = NSTextField(labelWithString: "\(TransferModel.modeLabel(p.Mode)) · \(p.Address.isEmpty ? "等待对端连入" : p.Address) · \(p.Keyed ? "有密钥" : "仅指纹")")
            meta.font = .systemFont(ofSize: 13, weight: .semibold)
            let pin = NSTextField(labelWithString: p.Pin)
            pin.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
            pin.textColor = MacTheme.inkMuted
            pin.isSelectable = true
            let st = NSTextField(labelWithString: p.Status.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? "等待同步" : p.Status)
            st.font = .systemFont(ofSize: 12)
            st.textColor = MacTheme.inkSub
            col.addArrangedSubview(meta)
            col.addArrangedSubview(pin)
            col.addArrangedSubview(st)
            row.addArrangedSubview(col)

            let sp = NSView()
            sp.setContentHuggingPriority(.defaultLow, for: .horizontal)
            row.addArrangedSubview(sp)

            let rev = ActionButton(title: "撤销") { [weak self] in self?.confirmRevoke(p) }
            row.addArrangedSubview(rev)
            peersStack.addArrangedSubview(row)
            row.widthAnchor.constraint(equalTo: peersStack.widthAnchor).isActive = true
        }
    }

    private func renderFound(_ found: [FoundPeer]) {
        foundStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        if found.isEmpty {
            let l = NSTextField(labelWithString: "暂未发现附近设备")
            l.font = .systemFont(ofSize: 12)
            l.textColor = MacTheme.inkMuted
            foundStack.addArrangedSubview(l)
            return
        }
        for f in found {
            let btn = ActionButton(title: "\(f.Address) · \(TransferModel.shortPin(f.Pin))") { [weak self] in
                guard let self = self else { return }
                self.modePopup.selectItem(at: 0)
                self.modeChanged()
                self.addrField.stringValue = f.Address
                self.pinField.stringValue = f.Pin
                self.permitField.stringValue = ""
                self.resetConfirm()
            }
            foundStack.addArrangedSubview(btn)
        }
    }

    private func confirmRevoke(_ p: PeerInfo) {
        let a = NSAlert()
        a.messageText = "撤销设备授权？"
        a.informativeText = "撤销后将断开与 \(p.Address.isEmpty ? TransferModel.shortPin(p.Pin) : p.Address) 的连接并阻止后续收发。"
        a.addButton(withTitle: "确认撤销")
        a.addButton(withTitle: "取消")
        if a.runModal() == .alertFirstButtonReturn {
            runControl(TransferModel.revokeJSON(pin: p.Pin)) { [weak self] reply in
                self?.setDevicesError(reply.ok ? "" : (reply.error ?? "撤销失败"))
            }
        }
    }

    @objc private func openDevices() { showScreen(devices: true) }
    @objc private func backToTransfer() { showScreen(devices: false) }

    @objc private func quickEnable() {
        runControl(TransferModel.simpleActionJSON("on")) { [weak self] reply in
            if !reply.ok {
                self?.transientNotice = reply.error ?? "开启共享失败"
                self?.refreshState()
            }
        }
    }

    @objc private func toggleSharing() {
        let isOn = latestState?.On == true
        if isOn { clearSensitiveFields() }
        runControl(TransferModel.simpleActionJSON(isOn ? "off" : "on")) { [weak self] reply in
            self?.setDevicesError(reply.ok ? "" : (reply.error ?? "切换共享状态失败"))
        }
    }

    @objc private func copyLocalPin() {
        guard let pin = latestState?.Pin, !pin.isEmpty else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(pin, forType: .string)
    }

    @objc private func modeChanged() {
        if keyVisible { toggleKeyVisibility() }
        relayBox.isHidden = modePopup.indexOfSelectedItem != 2
        permitField.stringValue = ""
        resetConfirm()
    }

    func controlTextDidChange(_ obj: Notification) {
        if let field = obj.object as? NSTextField, (field === keyField || field === keyPlainField) {
            permitField.stringValue = ""
        }
        resetConfirm()
    }

    @objc private func verifyCheckChanged() {
        if verifyCheck.state != .on { confirmedSig = ""; return }
        let pin = pinField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        guard TransferModel.isHex64(pin), verifyPreview.stringValue == TransferModel.pinGroups(pin) else {
            resetConfirm()
            setDevicesError("请先填写并核对完整的 64 位小写指纹")
            return
        }
        confirmedSig = currentSignature()
        setDevicesError("")
    }

    @objc private func generateKey() {
        guard let k = TransferModel.generateHexKey() else {
            setDevicesError("无法生成随机密钥")
            return
        }
        keyField.stringValue = k
        keyPlainField.stringValue = k
        keyVisible = false
        keyField.isHidden = false
        keyPlainField.isHidden = true
        permitField.stringValue = ""
        resetConfirm()
    }

    @objc private func toggleKeyVisibility() {
        let val = currentKeyValue()
        keyVisible.toggle()
        keyField.stringValue = val
        keyPlainField.stringValue = val
        keyField.isHidden = keyVisible
        keyPlainField.isHidden = !keyVisible
    }

    @objc private func derivePermit() {
        guard currentMode() == "relay" else { return }
        permitVersion += 1
        let version = permitVersion
        let key = currentKeyValue()
        runControl(TransferModel.permitJSON(key: key)) { [weak self] reply in
            guard self?.permitVersion == version, self?.currentMode() == "relay",
                  self?.currentKeyValue() == key else { return }
            if reply.ok {
                self?.permitField.stringValue = reply.permit ?? ""
                self?.setDevicesError("")
            } else {
                self?.permitField.stringValue = ""
                self?.setDevicesError(reply.error ?? "派生准入值失败")
            }
        }
    }

    @objc private func copyPermit() {
        let p = permitField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !p.isEmpty else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(p, forType: .string)
    }

    @objc private func submitApprove() {
        guard verifyCheck.state == .on, currentSignature() == confirmedSig else {
            resetConfirm()
            setDevicesError("请先核对另一台设备显示的完整 64 位指纹并勾选确认")
            return
        }
        let pin = pinField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        let addr = addrField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        runControl(TransferModel.approveJSON(pin: pin, address: addr, mode: currentMode(), key: currentKeyValue())) { [weak self] reply in
            if reply.ok {
                self?.clearSensitiveFields()
                self?.setDevicesError("")
            } else {
                self?.setDevicesError(reply.error ?? "批准设备失败")
            }
        }
    }

    private func currentKeyValue() -> String {
        (keyVisible ? keyPlainField.stringValue : keyField.stringValue).trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func currentMode() -> String {
        switch modePopup.indexOfSelectedItem {
        case 1: return "direct"
        case 2: return "relay"
        default: return "lan"
        }
    }

    private func currentSignature() -> String {
        "\(pinField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines))\0"
            + "\(addrField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines))\0"
            + "\(currentMode())\0\(currentKeyValue())"
    }

    private func resetConfirm() {
        permitVersion += 1
        confirmedSig = ""
        verifyCheck.state = .off
        let pin = pinField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        verifyPreview.stringValue = TransferModel.pinGroups(pin)
    }

    private func clearSensitiveFields() {
        keyField.stringValue = ""
        keyPlainField.stringValue = ""
        keyVisible = false
        keyField.isHidden = false
        keyPlainField.isHidden = true
        permitField.stringValue = ""
        resetConfirm()
    }

    private func setDevicesError(_ msg: String) {
        devicesErrorLabel.stringValue = msg
        devicesErrorLabel.isHidden = msg.isEmpty
    }

    private func runControl(_ json: String, completion: @escaping (ControlReply) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let reply = TransferBridge.sendControl(json)
            DispatchQueue.main.async {
                self?.refreshState()
                completion(reply)
            }
        }
    }

    private func makeCardBox(title: String) -> NSBox {
        let box = NSBox()
        box.title = title
        box.boxType = .primary
        box.contentViewMargins = NSSize(width: 14, height: 10)
        return box
    }

    private func labeledRow(_ label: String, _ view: NSView) -> NSView {
        let row = NSStackView()
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 10
        let l = NSTextField(labelWithString: label)
        l.font = .systemFont(ofSize: 12)
        l.textColor = MacTheme.inkSub
        l.translatesAutoresizingMaskIntoConstraints = false
        l.widthAnchor.constraint(equalToConstant: 68).isActive = true
        row.addArrangedSubview(l)
        row.addArrangedSubview(view)
        return row
    }

    private func categoryBadge(_ cat: String) -> String {
        switch cat {
        case "image": return "图片"
        case "video": return "视频"
        case "doc": return "文档"
        default: return "文件"
        }
    }
}
