import UIKit
import PhotosUI
import UniformTypeIdentifiers

private func submitMobile(_ file: MobileImport.File, _ snapshot: String) throws {
    guard !file.name.utf8.contains(0) else { throw ImportFailure("文件名无效") }
    try file.withReader { handle, _ in
        let fd = dup(handle.fileDescriptor)
        guard fd >= 0 else { throw ImportFailure("无法读取授权文件") }
        if let err = snapshot.withCString({ s in file.name.withCString { n in SGMobileSubmitFD(s, n, fd) } }) {
            defer { SGFree(err) }
            throw ImportFailure(String(cString: err))
        }
    }
}

private enum Theme {
    static let pageBg = UIColor(red: 0.980, green: 0.988, blue: 0.992, alpha: 1) // #FAFCFD
    static let cardBg = UIColor.white
    static let softBg = UIColor(red: 0.945, green: 0.961, blue: 0.973, alpha: 1) // #F1F5F8
    static let accent = UIColor(red: 0.133, green: 0.431, blue: 0.706, alpha: 1) // #226EB4
    static let brand = UIColor(red: 0.149, green: 0.475, blue: 0.729, alpha: 1) // #2679BA
    static let ink = UIColor(red: 0.090, green: 0.149, blue: 0.208, alpha: 1) // #172635
    static let inkSub = UIColor(red: 0.322, green: 0.396, blue: 0.475, alpha: 1) // #526579
    static let inkMuted = UIColor(red: 0.408, green: 0.486, blue: 0.549, alpha: 1) // #687C8C
    static let divider = UIColor(red: 0.875, green: 0.902, blue: 0.922, alpha: 1) // #DFE6EB
    static let track = UIColor(red: 0.894, green: 0.918, blue: 0.941, alpha: 1) // #E4EAF0
    static let green = UIColor(red: 0.090, green: 0.463, blue: 0.325, alpha: 1) // #177653
    static let warn = UIColor(red: 0.706, green: 0.325, blue: 0.035, alpha: 1) // #B45309
    static let danger = UIColor(red: 0.769, green: 0.243, blue: 0.243, alpha: 1) // #C43E3E
    static let dotOff = UIColor(red: 0.580, green: 0.639, blue: 0.722, alpha: 1)
}

private func makeTileIcon(category: String) -> UIView {
    let box = UIView()
    box.translatesAutoresizingMaskIntoConstraints = false
    box.layer.cornerRadius = 8
    NSLayoutConstraint.activate([
        box.widthAnchor.constraint(equalToConstant: 44),
        box.heightAnchor.constraint(equalToConstant: 44)
    ])
    let symbolName: String
    let tint: UIColor
    switch category {
    case "image":
        box.backgroundColor = UIColor(red: 0.875, green: 0.922, blue: 0.929, alpha: 1)
        symbolName = "photo"
        tint = UIColor(red: 0.329, green: 0.486, blue: 0.525, alpha: 1)
    case "video":
        box.backgroundColor = UIColor(red: 0.906, green: 0.941, blue: 0.980, alpha: 1)
        symbolName = "play.rectangle"
        tint = Theme.accent
    case "doc":
        box.backgroundColor = UIColor(red: 0.941, green: 0.929, blue: 0.965, alpha: 1)
        symbolName = "doc.text"
        tint = UIColor(red: 0.486, green: 0.439, blue: 0.580, alpha: 1)
    default:
        box.backgroundColor = Theme.softBg
        symbolName = "doc"
        tint = Theme.inkSub
    }
    let iv = UIImageView(image: UIImage(systemName: symbolName))
    iv.tintColor = tint
    iv.contentMode = .scaleAspectFit
    iv.translatesAutoresizingMaskIntoConstraints = false
    box.addSubview(iv)
    NSLayoutConstraint.activate([
        iv.centerXAnchor.constraint(equalTo: box.centerXAnchor),
        iv.centerYAnchor.constraint(equalTo: box.centerYAnchor),
        iv.widthAnchor.constraint(equalToConstant: 22),
        iv.heightAnchor.constraint(equalToConstant: 22)
    ])
    return box
}

private func makeDivider() -> UIView {
    let v = UIView()
    v.backgroundColor = Theme.divider
    v.translatesAutoresizingMaskIntoConstraints = false
    v.heightAnchor.constraint(equalToConstant: 1 / UIScreen.main.scale).isActive = true
    return v
}

private final class DestinationsSheetController: UIViewController {
    private var group: OutgoingGroup
    private let onStop: (DeliveryRow) -> Void
    private let fileLabel = UILabel()
    private let rowsStack = UIStackView()

    init(group: OutgoingGroup, onStop: @escaping (DeliveryRow) -> Void) {
        self.group = group
        self.onStop = onStop
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = Theme.cardBg

        let root = UIStackView()
        root.axis = .vertical
        root.spacing = 12
        root.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(root)
        let guide = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            root.topAnchor.constraint(equalTo: guide.topAnchor, constant: 22),
            root.leadingAnchor.constraint(equalTo: guide.leadingAnchor, constant: 22),
            root.trailingAnchor.constraint(equalTo: guide.trailingAnchor, constant: -22),
            root.bottomAnchor.constraint(lessThanOrEqualTo: guide.bottomAnchor, constant: -16)
        ])

        let title = UILabel()
        title.text = "发送去向"
        title.font = .systemFont(ofSize: 22, weight: .bold)
        title.textColor = Theme.ink
        root.addArrangedSubview(title)

        fileLabel.font = .systemFont(ofSize: 14)
        fileLabel.textColor = Theme.inkSub
        fileLabel.numberOfLines = 2
        root.addArrangedSubview(fileLabel)
        root.addArrangedSubview(makeDivider())

        let scroll = UIScrollView()
        rowsStack.axis = .vertical
        rowsStack.spacing = 0
        rowsStack.translatesAutoresizingMaskIntoConstraints = false
        scroll.addSubview(rowsStack)
        NSLayoutConstraint.activate([
            rowsStack.topAnchor.constraint(equalTo: scroll.topAnchor),
            rowsStack.leadingAnchor.constraint(equalTo: scroll.leadingAnchor),
            rowsStack.trailingAnchor.constraint(equalTo: scroll.trailingAnchor),
            rowsStack.bottomAnchor.constraint(equalTo: scroll.bottomAnchor),
            rowsStack.widthAnchor.constraint(equalTo: scroll.widthAnchor)
        ])
        root.addArrangedSubview(scroll)

        let note = UILabel()
        note.text = "停止发送不会撤回对方已收到的文件。"
        note.font = .systemFont(ofSize: 12)
        note.textColor = Theme.inkMuted
        note.numberOfLines = 0
        root.addArrangedSubview(note)

        update(group: group)
    }

    func update(group: OutgoingGroup) {
        self.group = group
        fileLabel.text = group.name
        rowsStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        for (idx, row) in group.rows.enumerated() {
            rowsStack.addArrangedSubview(makeRowView(row))
            if idx < group.rows.count - 1 {
                rowsStack.addArrangedSubview(makeDivider())
            }
        }
    }

    private func makeRowView(_ row: DeliveryRow) -> UIView {
        let container = UIStackView()
        container.axis = .horizontal
        container.alignment = .center
        container.spacing = 12
        container.isLayoutMarginsRelativeArrangement = true
        container.layoutMargins = UIEdgeInsets(top: 14, left: 0, bottom: 14, right: 0)

        let icon = UIImageView(image: UIImage(systemName: "desktopcomputer"))
        icon.tintColor = Theme.inkSub
        icon.contentMode = .scaleAspectFit
        icon.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            icon.widthAnchor.constraint(equalToConstant: 22),
            icon.heightAnchor.constraint(equalToConstant: 22)
        ])
        container.addArrangedSubview(icon)

        let info = UIStackView()
        info.axis = .vertical
        info.spacing = 4

        let dev = UILabel()
        dev.text = row.Device
        dev.font = .systemFont(ofSize: 15, weight: .semibold)
        dev.textColor = Theme.ink
        info.addArrangedSubview(dev)

        let detail = UILabel()
        detail.text = TransferModel.rowDetail(row)
        detail.font = .systemFont(ofSize: 13)
        detail.numberOfLines = 2
        switch row.Status {
        case "sending": detail.textColor = Theme.accent
        case "confirming", "unavailable": detail.textColor = Theme.warn
        case "error": detail.textColor = Theme.danger
        case "received": detail.textColor = Theme.green
        default: detail.textColor = Theme.inkSub
        }
        info.addArrangedSubview(detail)

        if (row.Status == "sending" || row.Status == "confirming"),
           let frac = TransferModel.progressFraction(sent: row.Sent, total: row.Total) {
            let prog = UIProgressView(progressViewStyle: .default)
            prog.trackTintColor = Theme.track
            prog.progressTintColor = Theme.accent
            prog.progress = Float(frac)
            info.addArrangedSubview(prog)
        }
        container.addArrangedSubview(info)

        if row.Cancelable {
            let stopBtn = UIButton(type: .system)
            stopBtn.setTitle("停止", for: .normal)
            stopBtn.titleLabel?.font = .systemFont(ofSize: 14, weight: .medium)
            stopBtn.tintColor = Theme.accent
            stopBtn.setContentHuggingPriority(.required, for: .horizontal)
            stopBtn.addAction(UIAction { [weak self] _ in
                self?.confirmStop(row)
            }, for: .touchUpInside)
            container.addArrangedSubview(stopBtn)
        }
        return container
    }

    private func confirmStop(_ row: DeliveryRow) {
        let alert = UIAlertController(
            title: "停止发往此设备？",
            message: "仅停止向「\(row.Device)」发送「\(row.Name)」，不影响其他文件或设备，也无法撤回对方已收到的文件。",
            preferredStyle: .alert
        )
        alert.addAction(UIAlertAction(title: "暂不停止", style: .cancel))
        alert.addAction(UIAlertAction(title: "确认停止", style: .destructive) { [weak self] _ in
            self?.onStop(row)
        })
        present(alert, animated: true)
    }
}

private final class DevicesViewController: UIViewController {
    private var latest: TransferState?
    private let onControl: (String, @escaping (ControlReply) -> Void) -> Void
    private let onMessage: (String) -> Void

    private let stateLabel = UILabel()
    private let powerButton = UIButton(type: .system)
    private let errorLabel = UILabel()
    private let localPinLabel = UILabel()
    private let localAddrLabel = UILabel()
    private let peersStack = UIStackView()
    private let pairCard = UIStackView()
    private let foundStack = UIStackView()
    private let modeControl = UISegmentedControl(items: ["同一局域网", "公网直连", "自建中继"])
    private let addrField = UITextField()
    private let pinField = UITextField()
    private let verifyPreview = UILabel()
    private let verifySwitch = UISwitch()
    private let keyField = UITextField()
    private let relayBox = UIStackView()
    private var permitVersion = 0
    private let permitField = UITextField()
    private var confirmedSig = ""

    init(initial: TransferState?,
         onControl: @escaping (String, @escaping (ControlReply) -> Void) -> Void,
         onMessage: @escaping (String) -> Void) {
        self.latest = initial
        self.onControl = onControl
        self.onMessage = onMessage
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError() }

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "我的设备"
        view.backgroundColor = Theme.pageBg

        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)
        let guide = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: guide.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: guide.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: guide.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: guide.bottomAnchor)
        ])

        let content = UIStackView()
        content.axis = .vertical
        content.spacing = 12
        content.translatesAutoresizingMaskIntoConstraints = false
        content.isLayoutMarginsRelativeArrangement = true
        content.layoutMargins = UIEdgeInsets(top: 14, left: 18, bottom: 24, right: 18)
        scroll.addSubview(content)
        NSLayoutConstraint.activate([
            content.topAnchor.constraint(equalTo: scroll.topAnchor),
            content.leadingAnchor.constraint(equalTo: scroll.leadingAnchor),
            content.trailingAnchor.constraint(equalTo: scroll.trailingAnchor),
            content.bottomAnchor.constraint(equalTo: scroll.bottomAnchor),
            content.widthAnchor.constraint(equalTo: scroll.widthAnchor)
        ])

        // 1. Power card
        let powerCard = makeCard()
        let powerRow = UIStackView()
        powerRow.axis = .horizontal
        powerRow.alignment = .center
        stateLabel.font = .systemFont(ofSize: 15, weight: .semibold)
        stateLabel.textColor = Theme.ink
        powerRow.addArrangedSubview(stateLabel)

        powerButton.layer.cornerRadius = 10
        powerButton.contentEdgeInsets = UIEdgeInsets(top: 8, left: 14, bottom: 8, right: 14)
        powerButton.titleLabel?.font = .systemFont(ofSize: 14, weight: .semibold)
        powerButton.addTarget(self, action: #selector(toggleSharing), for: .touchUpInside)
        powerButton.setContentHuggingPriority(.required, for: .horizontal)
        powerRow.addArrangedSubview(powerButton)
        powerCard.addArrangedSubview(powerRow)

        errorLabel.font = .systemFont(ofSize: 13)
        errorLabel.textColor = Theme.danger
        errorLabel.numberOfLines = 0
        errorLabel.isHidden = true
        powerCard.addArrangedSubview(errorLabel)
        content.addArrangedSubview(powerCard)

        // 2. Local device card
        let localCard = makeCard()
        localCard.addArrangedSubview(makeSectionHeading("本机设备指纹"))
        localPinLabel.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        localPinLabel.textColor = Theme.ink
        localPinLabel.numberOfLines = 0
        localCard.addArrangedSubview(localPinLabel)

        let copyPin = UIButton(type: .system)
        copyPin.setTitle("复制本机指纹", for: .normal)
        copyPin.contentHorizontalAlignment = .leading
        copyPin.addTarget(self, action: #selector(copyLocalPin), for: .touchUpInside)
        localCard.addArrangedSubview(copyPin)

        localAddrLabel.font = .systemFont(ofSize: 12)
        localAddrLabel.textColor = Theme.inkMuted
        localAddrLabel.numberOfLines = 0
        localCard.addArrangedSubview(localAddrLabel)
        content.addArrangedSubview(localCard)

        // 3. Approved peers card
        let peersCard = makeCard()
        peersCard.addArrangedSubview(makeSectionHeading("已批准设备"))
        peersStack.axis = .vertical
        peersStack.spacing = 8
        peersCard.addArrangedSubview(peersStack)
        content.addArrangedSubview(peersCard)

        // 4. Pairing card (shown when ON)
        configurePairCard()
        content.addArrangedSubview(pairCard)

        if let s = latest { apply(state: s) }
    }

    private func configurePairCard() {
        pairCard.axis = .vertical
        pairCard.spacing = 8
        pairCard.backgroundColor = Theme.cardBg
        pairCard.layer.cornerRadius = 14
        pairCard.layer.borderColor = Theme.divider.cgColor
        pairCard.layer.borderWidth = 1
        pairCard.isLayoutMarginsRelativeArrangement = true
        pairCard.layoutMargins = UIEdgeInsets(top: 14, left: 16, bottom: 16, right: 16)
        pairCard.isHidden = true

        pairCard.addArrangedSubview(makeSectionHeading("添加或更新设备"))
        let nearHint = makeHint("附近局域网设备（点选填入地址与指纹）")
        pairCard.addArrangedSubview(nearHint)
        foundStack.axis = .vertical
        foundStack.spacing = 6
        pairCard.addArrangedSubview(foundStack)

        pairCard.addArrangedSubview(makeHint("连接方式"))
        modeControl.selectedSegmentIndex = 0
        modeControl.addTarget(self, action: #selector(modeChanged), for: .valueChanged)
        pairCard.addArrangedSubview(modeControl)

        pairCard.addArrangedSubview(makeHint("对端或中继地址（IP:端口，公网被连方可留空）"))
        styleField(addrField, placeholder: "例如 192.168.1.20:43751")
        addrField.addTarget(self, action: #selector(formEdited), for: .editingChanged)
        pairCard.addArrangedSubview(addrField)

        pairCard.addArrangedSubview(makeHint("对方 64 位设备指纹"))
        styleField(pinField, placeholder: "64 位小写十六进制指纹", mono: true)
        pinField.addTarget(self, action: #selector(formEdited), for: .editingChanged)
        pairCard.addArrangedSubview(pinField)

        verifyPreview.font = .monospacedSystemFont(ofSize: 12, weight: .regular)
        verifyPreview.textColor = Theme.inkSub
        verifyPreview.numberOfLines = 0
        verifyPreview.text = "请填写完整的 64 位小写十六进制指纹"
        pairCard.addArrangedSubview(verifyPreview)

        let verifyRow = UIStackView()
        verifyRow.axis = .horizontal
        verifyRow.alignment = .center
        verifyRow.spacing = 10
        let vLbl = UILabel()
        vLbl.text = "我已在对方设备上核对完整 64 位指纹"
        vLbl.font = .systemFont(ofSize: 13)
        vLbl.textColor = Theme.ink
        vLbl.numberOfLines = 0
        verifySwitch.addTarget(self, action: #selector(verifySwitchChanged), for: .valueChanged)
        verifyRow.addArrangedSubview(vLbl)
        verifyRow.addArrangedSubview(verifySwitch)
        pairCard.addArrangedSubview(verifyRow)

        pairCard.addArrangedSubview(makeHint("共享密钥（局域网可选，公网/中继必填 64 位小写十六进制）"))
        styleField(keyField, placeholder: "留空或填入 64 位共享密钥", mono: true)
        keyField.isSecureTextEntry = true
        keyField.addTarget(self, action: #selector(keyEdited), for: .editingChanged)
        pairCard.addArrangedSubview(keyField)

        let keyButtons = UIStackView()
        keyButtons.axis = .horizontal
        keyButtons.spacing = 8
        keyButtons.distribution = .fillEqually
        let genBtn = UIButton(type: .system)
        genBtn.setTitle("生成 256 位密钥", for: .normal)
        genBtn.addTarget(self, action: #selector(generateKey), for: .touchUpInside)
        let toggleVis = UIButton(type: .system)
        toggleVis.setTitle("显示/隐藏", for: .normal)
        toggleVis.addTarget(self, action: #selector(toggleKeyVisibility), for: .touchUpInside)
        keyButtons.addArrangedSubview(genBtn)
        keyButtons.addArrangedSubview(toggleVis)
        pairCard.addArrangedSubview(keyButtons)

        relayBox.axis = .vertical
        relayBox.spacing = 6
        relayBox.isHidden = true
        let deriveBtn = UIButton(type: .system)
        deriveBtn.setTitle("派生中继准入值", for: .normal)
        deriveBtn.addTarget(self, action: #selector(derivePermit), for: .touchUpInside)
        relayBox.addArrangedSubview(deriveBtn)
        styleField(permitField, placeholder: "派生的中继准入值（交给自建中继，勿泄露共享密钥）", mono: true)
        permitField.isUserInteractionEnabled = false
        relayBox.addArrangedSubview(permitField)
        let copyPermit = UIButton(type: .system)
        copyPermit.setTitle("复制准入值", for: .normal)
        copyPermit.contentHorizontalAlignment = .leading
        copyPermit.addTarget(self, action: #selector(copyPermitValue), for: .touchUpInside)
        relayBox.addArrangedSubview(copyPermit)
        pairCard.addArrangedSubview(relayBox)

        let approveBtn = UIButton(type: .system)
        approveBtn.setTitle("批准此设备", for: .normal)
        approveBtn.setTitleColor(.white, for: .normal)
        approveBtn.titleLabel?.font = .systemFont(ofSize: 15, weight: .semibold)
        approveBtn.backgroundColor = Theme.accent
        approveBtn.layer.cornerRadius = 10
        approveBtn.heightAnchor.constraint(equalToConstant: 44).isActive = true
        approveBtn.addTarget(self, action: #selector(submitApprove), for: .touchUpInside)
        pairCard.addArrangedSubview(approveBtn)
    }

    func apply(state: TransferState) {
        latest = state
        stateLabel.text = state.StopPending ? "网络已停止 · 关闭尚未保存"
            : (state.On ? "共享已开启" : "共享未开启")
        powerButton.setTitle(state.StopPending ? "重试保存关闭" : (state.On ? "关闭共享" : "开启共享"), for: .normal)
        powerButton.backgroundColor = state.On ? Theme.softBg : Theme.accent
        powerButton.setTitleColor(state.On ? Theme.ink : .white, for: .normal)

        localPinLabel.text = state.Pin.isEmpty ? "正在初始化…" : TransferModel.pinGroups(state.Pin)
        localAddrLabel.text = state.addressesList.isEmpty
            ? "当前无可用本机局域网地址"
            : "本机地址：" + state.addressesList.joined(separator: " / ")

        pairCard.isHidden = !state.On
        renderPeers(state.peersList)
        renderFound(state.foundList)
    }

    private func renderPeers(_ peers: [PeerInfo]) {
        peersStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        if peers.isEmpty {
            let empty = makeHint("尚未批准任何设备，不会发送文件。")
            peersStack.addArrangedSubview(empty)
            return
        }
        for p in peers {
            let box = UIStackView()
            box.axis = .vertical
            box.spacing = 4
            box.backgroundColor = Theme.softBg
            box.layer.cornerRadius = 10
            box.isLayoutMarginsRelativeArrangement = true
            box.layoutMargins = UIEdgeInsets(top: 10, left: 12, bottom: 10, right: 12)

            let head = UIStackView()
            head.axis = .horizontal
            head.alignment = .center
            let meta = UILabel()
            meta.text = "\(TransferModel.modeLabel(p.Mode)) · \(p.Address.isEmpty ? "等待对端连入" : p.Address) · \(p.Keyed ? "有密钥" : "仅指纹")"
            meta.font = .systemFont(ofSize: 13, weight: .semibold)
            meta.textColor = Theme.ink
            meta.numberOfLines = 2
            head.addArrangedSubview(meta)

            let revoke = UIButton(type: .system)
            revoke.setTitle("撤销", for: .normal)
            revoke.setTitleColor(Theme.danger, for: .normal)
            revoke.setContentHuggingPriority(.required, for: .horizontal)
            revoke.addAction(UIAction { [weak self] _ in self?.confirmRevoke(p) }, for: .touchUpInside)
            head.addArrangedSubview(revoke)
            box.addArrangedSubview(head)

            let pinLbl = UILabel()
            pinLbl.text = p.Pin
            pinLbl.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
            pinLbl.textColor = Theme.inkMuted
            pinLbl.numberOfLines = 0
            box.addArrangedSubview(pinLbl)

            let stLbl = UILabel()
            stLbl.text = p.Status.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? "等待同步" : p.Status
            stLbl.font = .systemFont(ofSize: 12)
            stLbl.textColor = Theme.inkSub
            stLbl.numberOfLines = 0
            box.addArrangedSubview(stLbl)
            peersStack.addArrangedSubview(box)
        }
    }

    private func renderFound(_ found: [FoundPeer]) {
        foundStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        if found.isEmpty {
            foundStack.addArrangedSubview(makeHint("暂未发现附近设备"))
            return
        }
        for f in found {
            let btn = UIButton(type: .system)
            btn.setTitle("\(f.Address) · \(TransferModel.shortPin(f.Pin))", for: .normal)
            btn.contentHorizontalAlignment = .leading
            btn.addAction(UIAction { [weak self] _ in
                guard let self = self else { return }
                self.modeControl.selectedSegmentIndex = 0
                self.modeChanged()
                self.addrField.text = f.Address
                self.pinField.text = f.Pin
                self.permitField.text = ""
                self.resetConfirm()
            }, for: .touchUpInside)
            foundStack.addArrangedSubview(btn)
        }
    }

    private func confirmRevoke(_ peer: PeerInfo) {
        let label = peer.Address.isEmpty ? TransferModel.shortPin(peer.Pin) : peer.Address
        let alert = UIAlertController(
            title: "撤销设备授权？",
            message: "撤销后将断开与 \(label) 的连接并阻止后续收发，已交付文件不会远程收回。",
            preferredStyle: .alert
        )
        alert.addAction(UIAlertAction(title: "取消", style: .cancel))
        alert.addAction(UIAlertAction(title: "确认撤销", style: .destructive) { [weak self] _ in
            self?.onControl(TransferModel.revokeJSON(pin: peer.Pin)) { reply in
                self?.setError(reply.ok ? "" : (reply.error ?? "撤销失败"))
                if reply.ok { self?.onMessage("已撤销设备授权") }
            }
        })
        present(alert, animated: true)
    }

    @objc private func toggleSharing() {
        let isOn = latest?.On == true
        let pending = latest?.StopPending == true
        if isOn { clearSensitiveFields() }
        onControl(TransferModel.simpleActionJSON((isOn || pending) ? "off" : "on")) { [weak self] reply in
            self?.setError(reply.ok ? "" : (reply.error ?? "切换共享状态失败"))
        }
    }

    @objc private func copyLocalPin() {
        guard let pin = latest?.Pin, !pin.isEmpty else { return }
        UIPasteboard.general.string = pin
        onMessage("已复制本机 64 位指纹")
    }

    @objc private func modeChanged() {
        keyField.isSecureTextEntry = true
        relayBox.isHidden = modeControl.selectedSegmentIndex != 2
        permitField.text = ""
        resetConfirm()
    }

    @objc private func formEdited() { resetConfirm() }
    @objc private func keyEdited() { permitField.text = ""; resetConfirm() }

    @objc private func verifySwitchChanged() {
        if !verifySwitch.isOn { confirmedSig = ""; return }
        let pin = (pinField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        guard TransferModel.isHex64(pin), verifyPreview.text == TransferModel.pinGroups(pin) else {
            resetConfirm()
            setError("请先填写并核对完整的 64 位小写指纹")
            return
        }
        confirmedSig = currentSignature()
        setError("")
    }

    @objc private func generateKey() {
        guard let k = TransferModel.generateHexKey() else {
            setError("无法生成随机密钥")
            return
        }
        keyField.isSecureTextEntry = true
        keyField.text = k
        permitField.text = ""
        resetConfirm()
    }

    @objc private func toggleKeyVisibility() {
        keyField.isSecureTextEntry.toggle()
    }

    @objc private func derivePermit() {
        guard currentMode() == "relay" else { return }
        permitVersion += 1
        let version = permitVersion
        let key = (keyField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        onControl(TransferModel.permitJSON(key: key)) { [weak self] reply in
            guard self?.permitVersion == version, self?.currentMode() == "relay",
                  self?.keyField.text?.trimmingCharacters(in: .whitespacesAndNewlines) == key else { return }
            if reply.ok {
                self?.permitField.text = reply.permit ?? ""
                self?.setError("")
            } else {
                self?.permitField.text = ""
                self?.setError(reply.error ?? "派生准入值失败")
            }
        }
    }

    @objc private func copyPermitValue() {
        let p = (permitField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        guard !p.isEmpty else { return }
        UIPasteboard.general.string = p
        onMessage("已复制中继准入值")
    }

    @objc private func submitApprove() {
        let sig = currentSignature()
        guard verifySwitch.isOn, sig == confirmedSig else {
            resetConfirm()
            setError("请先核对另一台设备显示的完整 64 位指纹并开启确认")
            return
        }
        let pin = (pinField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let addr = (addrField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let key = (keyField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        onControl(TransferModel.approveJSON(pin: pin, address: addr, mode: currentMode(), key: key)) { [weak self] reply in
            if reply.ok {
                self?.clearSensitiveFields()
                self?.setError("")
                self?.onMessage("已批准设备，待双方同步后即可收发")
            } else {
                self?.setError(reply.error ?? "批准设备失败")
            }
        }
    }

    private func currentMode() -> String {
        switch modeControl.selectedSegmentIndex {
        case 1: return "direct"
        case 2: return "relay"
        default: return "lan"
        }
    }

    private func currentSignature() -> String {
        "\((pinField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines))\0"
            + "\((addrField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines))\0"
            + "\(currentMode())\0"
            + "\((keyField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines))"
    }

    private func resetConfirm() {
        permitVersion += 1
        confirmedSig = ""
        if verifySwitch.isOn { verifySwitch.setOn(false, animated: false) }
        let pin = (pinField.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        verifyPreview.text = TransferModel.pinGroups(pin)
    }

    func clearSensitiveFields() {
        keyField.text = ""
        keyField.isSecureTextEntry = true
        permitField.text = ""
        resetConfirm()
    }

    private func setError(_ text: String) {
        errorLabel.text = text
        errorLabel.isHidden = text.isEmpty
    }

    private func makeCard() -> UIStackView {
        let card = UIStackView()
        card.axis = .vertical
        card.spacing = 8
        card.backgroundColor = Theme.cardBg
        card.layer.cornerRadius = 14
        card.layer.borderColor = Theme.divider.cgColor
        card.layer.borderWidth = 1
        card.isLayoutMarginsRelativeArrangement = true
        card.layoutMargins = UIEdgeInsets(top: 14, left: 16, bottom: 14, right: 16)
        return card
    }

    private func makeSectionHeading(_ text: String) -> UILabel {
        let l = UILabel()
        l.text = text
        l.font = .systemFont(ofSize: 15, weight: .semibold)
        l.textColor = Theme.ink
        return l
    }

    private func makeHint(_ text: String) -> UILabel {
        let l = UILabel()
        l.text = text
        l.font = .systemFont(ofSize: 12)
        l.textColor = Theme.inkMuted
        l.numberOfLines = 0
        return l
    }

    private func styleField(_ tf: UITextField, placeholder: String, mono: Bool = false) {
        tf.placeholder = placeholder
        tf.borderStyle = .roundedRect
        tf.autocapitalizationType = .none
        tf.autocorrectionType = .no
        tf.font = mono ? .monospacedSystemFont(ofSize: 13, weight: .regular) : .systemFont(ofSize: 14)
    }
}

private final class TransferViewController: UIViewController, UIDocumentPickerDelegate, PHPickerViewControllerDelegate {
    private var selection: String?
    private var busy = false
    private struct Recipient: Decodable { let ID, Label: String }
    private var pendingChoice: ((String) -> Void)?
    private var pendingDiscard: (() throws -> Void)?
    private var choiceCeiling: String?
    private var recipients: [Recipient] = []
    private let recipientList = UIStackView()
    private let confirmBtn = UIButton(type: .system)
    private let discardBtn = UIButton(type: .system)
    private var latestState: TransferState?
    private var transientNotice = ""
    private var pollTimer: Timer?
    private var activeDestFileID: String?
    private weak var destSheet: DestinationsSheetController?
    private weak var devicesVC: DevicesViewController?

    private let statusDot = UIView()
    private let statusFactLabel = UILabel()
    private let quickPowerButton = UIButton(type: .system)
    private let bannerContainer = UIStackView()
    private let bannerLabel = UILabel()
    private let choiceBar = UIStackView()
    private let draftBanner = UIButton(type: .system)
    private let feedStack = UIStackView()

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = Theme.pageBg
        navigationController?.setNavigationBarHidden(true, animated: false)

        do {
            let support = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
            var dir = support.appendingPathComponent("Sharing", isDirectory: true)
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            var attrs = URLResourceValues()
            attrs.isExcludedFromBackup = true
            try dir.setResourceValues(attrs)
            guard dir.path.withCString({ SGMobileNative($0) }) != 0 else {
                throw CocoaError(.fileWriteUnknown)
            }
            do {
                let u = try ImportSlot.root().appendingPathComponent("recipients")
                if let err = u.path.withCString({ SGMobileMirror($0) }) {
                    defer { SGFree(err) }
                    transientNotice = String(cString: err)
                }
            } catch {
                transientNotice = error.localizedDescription
            }
            buildUI()
            refreshState()
        } catch {
            let label = UILabel(frame: view.bounds)
            label.text = "无法打开拾光的本机存储"
            label.textAlignment = .center
            label.textColor = Theme.ink
            view.addSubview(label)
        }
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        navigationController?.setNavigationBarHidden(true, animated: animated)
        startPolling()
        refreshState()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        navigationController?.setNavigationBarHidden(false, animated: animated)
    }

    private func startPolling() {
        pollTimer?.invalidate()
        pollTimer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: true) { [weak self] _ in
            self?.refreshState()
        }
    }

    private func buildUI() {
        let guide = view.safeAreaLayoutGuide

        // Top bar
        let topBar = UIStackView()
        topBar.axis = .horizontal
        topBar.alignment = .center
        topBar.spacing = 10
        topBar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(topBar)

        let badge = UIView()
        badge.backgroundColor = Theme.brand
        badge.layer.cornerRadius = 7
        badge.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            badge.widthAnchor.constraint(equalToConstant: 26),
            badge.heightAnchor.constraint(equalToConstant: 26)
        ])
        let spark = UIImageView(image: UIImage(systemName: "sparkle"))
        spark.tintColor = .white
        spark.translatesAutoresizingMaskIntoConstraints = false
        badge.addSubview(spark)
        NSLayoutConstraint.activate([
            spark.centerXAnchor.constraint(equalTo: badge.centerXAnchor),
            spark.centerYAnchor.constraint(equalTo: badge.centerYAnchor),
            spark.widthAnchor.constraint(equalToConstant: 16),
            spark.heightAnchor.constraint(equalToConstant: 16)
        ])
        topBar.addArrangedSubview(badge)

        let brand = UILabel()
        brand.text = "拾光"
        brand.font = .systemFont(ofSize: 17, weight: .semibold)
        brand.textColor = Theme.ink
        topBar.addArrangedSubview(brand)

        let devicesBtn = UIButton(type: .system)
        devicesBtn.setImage(UIImage(systemName: "laptopcomputer.and.iphone"), for: .normal)
        devicesBtn.tintColor = Theme.inkSub
        devicesBtn.accessibilityLabel = "我的设备"
        devicesBtn.setContentHuggingPriority(.required, for: .horizontal)
        devicesBtn.addTarget(self, action: #selector(openDevices), for: .touchUpInside)
        topBar.addArrangedSubview(devicesBtn)

        // Bottom fixed "发送文件" primary button
        let sendBtn = UIButton(type: .system)
        sendBtn.setTitle("  发送文件", for: .normal)
        sendBtn.setImage(UIImage(systemName: "paperplane"), for: .normal)
        sendBtn.tintColor = .white
        sendBtn.setTitleColor(.white, for: .normal)
        sendBtn.titleLabel?.font = .systemFont(ofSize: 16, weight: .semibold)
        sendBtn.backgroundColor = Theme.accent
        sendBtn.layer.cornerRadius = 12
        sendBtn.translatesAutoresizingMaskIntoConstraints = false
        sendBtn.addTarget(self, action: #selector(showSendMenu), for: .touchUpInside)
        view.addSubview(sendBtn)

        // Scrollable single-column body
        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)

        NSLayoutConstraint.activate([
            topBar.topAnchor.constraint(equalTo: guide.topAnchor, constant: 10),
            topBar.leadingAnchor.constraint(equalTo: guide.leadingAnchor, constant: 20),
            topBar.trailingAnchor.constraint(equalTo: guide.trailingAnchor, constant: -20),

            sendBtn.leadingAnchor.constraint(equalTo: guide.leadingAnchor, constant: 20),
            sendBtn.trailingAnchor.constraint(equalTo: guide.trailingAnchor, constant: -20),
            sendBtn.bottomAnchor.constraint(equalTo: guide.bottomAnchor, constant: -14),
            sendBtn.heightAnchor.constraint(equalToConstant: 48),

            scroll.topAnchor.constraint(equalTo: topBar.bottomAnchor, constant: 12),
            scroll.leadingAnchor.constraint(equalTo: guide.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: guide.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: sendBtn.topAnchor, constant: -10)
        ])

        let content = UIStackView()
        content.axis = .vertical
        content.spacing = 12
        content.translatesAutoresizingMaskIntoConstraints = false
        content.isLayoutMarginsRelativeArrangement = true
        content.layoutMargins = UIEdgeInsets(top: 6, left: 20, bottom: 16, right: 20)
        scroll.addSubview(content)
        NSLayoutConstraint.activate([
            content.topAnchor.constraint(equalTo: scroll.topAnchor),
            content.leadingAnchor.constraint(equalTo: scroll.leadingAnchor),
            content.trailingAnchor.constraint(equalTo: scroll.trailingAnchor),
            content.bottomAnchor.constraint(equalTo: scroll.bottomAnchor),
            content.widthAnchor.constraint(equalTo: scroll.widthAnchor)
        ])

        let heading = UILabel()
        heading.text = "传输"
        heading.font = .systemFont(ofSize: 34, weight: .bold)
        heading.textColor = Theme.ink
        content.addArrangedSubview(heading)

        // Status row
        let statusRow = UIStackView()
        statusRow.axis = .horizontal
        statusRow.alignment = .center
        statusRow.spacing = 8

        statusDot.layer.cornerRadius = 4
        statusDot.backgroundColor = Theme.dotOff
        statusDot.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            statusDot.widthAnchor.constraint(equalToConstant: 8),
            statusDot.heightAnchor.constraint(equalToConstant: 8)
        ])
        statusRow.addArrangedSubview(statusDot)

        statusFactLabel.text = "正在读取共享状态"
        statusFactLabel.font = .systemFont(ofSize: 14)
        statusFactLabel.textColor = Theme.inkSub
        statusRow.addArrangedSubview(statusFactLabel)

        quickPowerButton.titleLabel?.font = .systemFont(ofSize: 14, weight: .medium)
        quickPowerButton.setContentHuggingPriority(.required, for: .horizontal)
        quickPowerButton.addTarget(self, action: #selector(quickPowerTapped), for: .touchUpInside)
        quickPowerButton.isHidden = true
        statusRow.addArrangedSubview(quickPowerButton)
        content.addArrangedSubview(statusRow)

        // Notice / pending confirmation banner
        bannerContainer.axis = .vertical
        bannerContainer.spacing = 8
        bannerContainer.backgroundColor = Theme.softBg
        bannerContainer.layer.cornerRadius = 10
        bannerContainer.layer.borderColor = Theme.divider.cgColor
        bannerContainer.layer.borderWidth = 1
        bannerContainer.isLayoutMarginsRelativeArrangement = true
        bannerContainer.layoutMargins = UIEdgeInsets(top: 10, left: 12, bottom: 10, right: 12)
        bannerContainer.isHidden = true

        bannerLabel.font = .systemFont(ofSize: 13)
        bannerLabel.textColor = Theme.inkSub
        bannerLabel.numberOfLines = 0
        bannerContainer.addArrangedSubview(bannerLabel)

        recipientList.axis = .vertical
        recipientList.isHidden = true
        bannerContainer.addArrangedSubview(recipientList)
        choiceBar.axis = .horizontal
        choiceBar.distribution = .fillEqually
        choiceBar.spacing = 8
        confirmBtn.setTitle("确认发送", for: .normal)
        confirmBtn.setTitleColor(.white, for: .normal)
        confirmBtn.backgroundColor = Theme.accent
        confirmBtn.layer.cornerRadius = 8
        confirmBtn.heightAnchor.constraint(equalToConstant: 36).isActive = true
        confirmBtn.addTarget(self, action: #selector(confirmPicked), for: .touchUpInside)
        let cancelBtn = UIButton(type: .system)
        cancelBtn.setTitle("取消", for: .normal)
        cancelBtn.setTitleColor(Theme.ink, for: .normal)
        cancelBtn.backgroundColor = Theme.cardBg
        cancelBtn.layer.cornerRadius = 8
        cancelBtn.heightAnchor.constraint(equalToConstant: 36).isActive = true
        cancelBtn.addTarget(self, action: #selector(cancelPicked), for: .touchUpInside)
        choiceBar.addArrangedSubview(confirmBtn)
        choiceBar.addArrangedSubview(cancelBtn)
        discardBtn.setTitle("丢弃暂存", for: .normal)
        discardBtn.setTitleColor(Theme.danger, for: .normal)
        discardBtn.addTarget(self, action: #selector(discardPicked), for: .touchUpInside)
        choiceBar.addArrangedSubview(discardBtn)
        choiceBar.isHidden = true
        bannerContainer.addArrangedSubview(choiceBar)
        content.addArrangedSubview(bannerContainer)

        draftBanner.setTitle("处理其他应用分享的文件", for: .normal)
        draftBanner.setTitleColor(Theme.accent, for: .normal)
        draftBanner.titleLabel?.font = .systemFont(ofSize: 14, weight: .medium)
        draftBanner.backgroundColor = Theme.cardBg
        draftBanner.layer.cornerRadius = 10
        draftBanner.layer.borderColor = Theme.divider.cgColor
        draftBanner.layer.borderWidth = 1
        draftBanner.heightAnchor.constraint(equalToConstant: 42).isActive = true
        draftBanner.addTarget(self, action: #selector(reviewDraft), for: .touchUpInside)
        draftBanner.isHidden = true
        content.addArrangedSubview(draftBanner)

        feedStack.axis = .vertical
        feedStack.spacing = 0
        content.addArrangedSubview(feedStack)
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
        statusDot.backgroundColor = state.StopPending ? Theme.warn : (state.On ? Theme.green : Theme.dotOff)
        statusFactLabel.text = TransferModel.connectionFact(state)

        if state.StopPending {
            quickPowerButton.setTitle("重试保存关闭", for: .normal)
            quickPowerButton.tintColor = Theme.warn
            quickPowerButton.isHidden = false
        } else if !state.On {
            quickPowerButton.setTitle("开启共享", for: .normal)
            quickPowerButton.tintColor = Theme.accent
            quickPowerButton.isHidden = false
        } else {
            quickPowerButton.isHidden = true
        }

        let msgs = [state.Warning, state.Notice, transientNotice].filter { !$0.isEmpty }
        bannerLabel.text = msgs.joined(separator: "\n")
        bannerContainer.isHidden = msgs.isEmpty && choiceBar.isHidden

        if changed { renderFeed(state) }

        if let sheet = destSheet, let fid = activeDestFileID {
            let groups = TransferModel.groupOutgoing(state.outgoingList, peers: state.peersList)
            if let live = groups.first(where: { $0.fileID == fid }) {
                sheet.update(group: live)
            } else {
                sheet.dismiss(animated: true)
            }
        }
        devicesVC?.apply(state: state)
    }

    private func renderFeed(_ state: TransferState) {
        feedStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        let feed = TransferModel.buildFeed(state)
        if feed.isEmpty {
            let box = UIStackView()
            box.axis = .vertical
            box.alignment = .center
            box.spacing = 8
            box.backgroundColor = Theme.cardBg
            box.layer.cornerRadius = 14
            box.layer.borderColor = Theme.divider.cgColor
            box.layer.borderWidth = 1
            box.isLayoutMarginsRelativeArrangement = true
            box.layoutMargins = UIEdgeInsets(top: 26, left: 20, bottom: 26, right: 20)

            let title = UILabel()
            title.font = .systemFont(ofSize: 16, weight: .semibold)
            title.textColor = Theme.ink
            let desc = UILabel()
            desc.font = .systemFont(ofSize: 13)
            desc.textColor = Theme.inkMuted
            desc.numberOfLines = 0
            desc.textAlignment = .center

            if state.StopPending {
                title.text = "关闭尚未保存"
                desc.text = "网络已停止。请恢复本机存储空间后点“重试保存关闭”。"
            } else if !state.On {
                title.text = "共享未开启"
                desc.text = "开启共享并配对设备后，可在此查看近期收发记录。"
            } else {
                title.text = "暂无近期传输"
                desc.text = state.peersList.isEmpty
                    ? "请先点右上角进入“我的设备”完成双端配对。"
                    : "点下方“发送文件”或通过系统分享导入拾光。"
            }
            box.addArrangedSubview(title)
            box.addArrangedSubview(desc)

            if !state.On && !state.StopPending {
                let openBtn = UIButton(type: .system)
                openBtn.setTitle("打开我的设备", for: .normal)
                openBtn.addTarget(self, action: #selector(openDevices), for: .touchUpInside)
                box.addArrangedSubview(openBtn)
            }
            feedStack.addArrangedSubview(box)
            return
        }

        let now = Date()
        var currentDate = ""
        for (idx, entry) in feed.enumerated() {
            let group = TransferModel.formatDateGroup(entry.created, now: now)
            if !group.isEmpty && group != currentDate {
                currentDate = group
                feedStack.addArrangedSubview(makeDateHeader(group))
            }
            feedStack.addArrangedSubview(makeFeedRow(entry))
            if idx < feed.count - 1 {
                feedStack.addArrangedSubview(makeDivider())
            }
        }
    }

    private func makeDateHeader(_ label: String) -> UIView {
        let row = UIStackView()
        row.axis = .horizontal
        row.alignment = .center
        row.spacing = 10
        row.isLayoutMarginsRelativeArrangement = true
        row.layoutMargins = UIEdgeInsets(top: 6, left: 0, bottom: 8, right: 0)
        let lbl = UILabel()
        lbl.text = label
        lbl.font = .systemFont(ofSize: 13, weight: .medium)
        lbl.textColor = Theme.inkMuted
        lbl.setContentHuggingPriority(.required, for: .horizontal)
        row.addArrangedSubview(lbl)
        row.addArrangedSubview(makeDivider())
        return row
    }

    private func makeFeedRow(_ entry: FeedEntry) -> UIView {
        let control = UIControl()
        let row = UIStackView()
        row.axis = .horizontal
        row.alignment = .center
        row.spacing = 14
        row.isUserInteractionEnabled = false
        row.translatesAutoresizingMaskIntoConstraints = false
        control.addSubview(row)
        NSLayoutConstraint.activate([
            row.topAnchor.constraint(equalTo: control.topAnchor, constant: 14),
            row.leadingAnchor.constraint(equalTo: control.leadingAnchor),
            row.trailingAnchor.constraint(equalTo: control.trailingAnchor),
            row.bottomAnchor.constraint(equalTo: control.bottomAnchor, constant: -14)
        ])

        let tile = makeTileIcon(category: TransferModel.fileCategory(entry.name))
        row.addArrangedSubview(tile)
        TransferBridge.thumbnail(entry) { [weak tile] image in
            guard let tile = tile else { return }
            let preview = UIImageView(frame: tile.bounds)
            preview.image = UIImage(cgImage: image)
            preview.contentMode = .scaleAspectFill
            preview.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            tile.clipsToBounds = true
            tile.addSubview(preview)
        }

        let textCol = UIStackView()
        textCol.axis = .vertical
        textCol.spacing = 4

        let name = UILabel()
        name.text = entry.name
        name.font = .systemFont(ofSize: 16, weight: .semibold)
        name.textColor = Theme.ink
        name.lineBreakMode = .byTruncatingMiddle
        textCol.addArrangedSubview(name)

        let sub = UILabel()
        sub.font = .systemFont(ofSize: 12)
        sub.textColor = Theme.inkSub
        sub.numberOfLines = 2
        switch entry {
        case .outgoing(let g):
            sub.text = TransferModel.outgoingSubtitle(g)
            textCol.addArrangedSubview(sub)
            if let active = TransferModel.activeProgressRow(g),
               let frac = TransferModel.progressFraction(sent: active.Sent, total: active.Total) {
                let prog = UIProgressView(progressViewStyle: .default)
                prog.trackTintColor = Theme.track
                prog.progressTintColor = Theme.accent
                prog.progress = Float(frac)
                textCol.addArrangedSubview(prog)
            }
        case .inbox(let item):
            sub.text = TransferModel.inboxSubtitle(item)
            textCol.addArrangedSubview(sub)
        }
        row.addArrangedSubview(textCol)

        let chev = UIImageView(image: UIImage(systemName: "chevron.right"))
        chev.tintColor = Theme.inkMuted
        chev.setContentHuggingPriority(.required, for: .horizontal)
        row.addArrangedSubview(chev)

        control.addAction(UIAction { [weak self] _ in
            guard let self = self else { return }
            switch entry {
            case .outgoing(let g): self.presentDestinations(g)
            case .inbox(let item): self.exportInbox(item.ID)
            }
        }, for: .touchUpInside)
        return control
    }

    private func presentDestinations(_ group: OutgoingGroup) {
        activeDestFileID = group.fileID
        let sheet = DestinationsSheetController(group: group) { [weak self] row in
            self?.runControl(TransferModel.cancelDeliveryJSON(itemID: row.ID, pin: row.Pin)) { reply in
                self?.message(reply.ok ? "已停止向该设备投递" : (reply.error ?? "取消失败"))
            }
        }
        if let presentation = sheet.sheetPresentationController {
            presentation.detents = [.medium(), .large()]
            presentation.prefersGrabberVisible = true
            presentation.preferredCornerRadius = 22
        }
        destSheet = sheet
        present(sheet, animated: true)
    }

    private func exportInbox(_ id: String) {
        guard let ptr = id.withCString({ SGExport($0) }) else {
            message("文件不可用或已过期")
            return
        }
        defer { SGFree(ptr) }
        let sheet = UIActivityViewController(activityItems: [URL(fileURLWithPath: String(cString: ptr))], applicationActivities: nil)
        if let pop = sheet.popoverPresentationController {
            pop.sourceView = view
            pop.sourceRect = CGRect(x: view.bounds.midX, y: view.bounds.midY, width: 1, height: 1)
        }
        present(sheet, animated: true)
    }

    @objc private func openDevices() {
        let vc = DevicesViewController(
            initial: latestState,
            onControl: { [weak self] json, cb in self?.runControl(json, completion: cb) },
            onMessage: { [weak self] text in self?.message(text) }
        )
        devicesVC = vc
        navigationController?.pushViewController(vc, animated: true)
    }

    @objc private func quickPowerTapped() {
        let pending = latestState?.StopPending == true
        runControl(TransferModel.simpleActionJSON(pending ? "off" : "on")) { [weak self] reply in
            if !reply.ok { self?.message(reply.error ?? "操作失败") }
        }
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

    private func message(_ text: String) {
        transientNotice = text
        if let s = latestState { apply(state: s) } else {
            bannerLabel.text = text
            bannerContainer.isHidden = text.isEmpty && choiceBar.isHidden
        }
    }

    // ---- Existing native send / picker / paste / share-extension flows (unchanged authorization model) ----

    private func ceiling() -> String? {
        guard let p = SGMobileCapture() else { message("共享未打开"); return nil }
        defer { SGFree(p) }
        let s = String(cString: p)
        guard s.hasPrefix("{") else { message(s); return nil }
        return s
    }

    private func startChoice() -> String? {
        guard !busy, selection == nil, pendingChoice == nil else {
            message("请先完成当前导入")
            return nil
        }
        return ceiling()
    }

    @objc private func showSendMenu() {
        let sheet = UIAlertController(title: "发送文件", message: "只在主动选择时读取图片或文件，仅发往选择时已就绪的设备。", preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "选择图片", style: .default) { [weak self] _ in self?.pickPhoto() })
        sheet.addAction(UIAlertAction(title: "选择文件", style: .default) { [weak self] _ in self?.pickFile() })
        sheet.addAction(UIAlertAction(title: "粘贴发送", style: .default) { [weak self] _ in self?.pasteFile() })
        sheet.addAction(UIAlertAction(title: "处理其他应用分享的文件", style: .default) { [weak self] _ in self?.reviewDraft() })
        sheet.addAction(UIAlertAction(title: "取消", style: .cancel))
        if let pop = sheet.popoverPresentationController {
            pop.sourceView = view
            pop.sourceRect = CGRect(x: view.bounds.midX, y: view.bounds.maxY - 60, width: 1, height: 1)
        }
        present(sheet, animated: true)
    }

    private nonisolated func finish(_ result: Result<MobileImport.File, Error>, _ s: String) {
        let text: String
        do {
            let file = try result.get()
            try submitMobile(file, s)
            text = "已加入本机发送队列"
        } catch {
            text = error.localizedDescription
        }
        DispatchQueue.main.async {
            self.busy = false
            self.message(text)
            self.refreshState()
        }
    }

    private func pasteFile() {
        guard let s = startChoice() else { return }
        let items = UIPasteboard.general.itemProviders
        guard items.count == 1 else { message("请复制一张图片或一个获准文件"); return }
        let provider = items[0]
        reviewPicked("粘贴的文件", frozen: s) { [weak self] narrowed in
            MobileImport.read(provider, paste: true) { self?.finish($0, narrowed) }
        }
    }

    private func choose(_ frozen: String, _ selection: String) throws -> String {
        guard let ptr = frozen.withCString({ f in selection.withCString { SGMobileChoose(f, $0) } }) else {
            throw ImportFailure("无法读取收件范围")
        }
        defer { SGFree(ptr) }
        let reply = String(cString: ptr)
        guard reply.hasPrefix(selection.isEmpty ? "[" : "{") else { throw ImportFailure(reply) }
        return reply
    }

    private func reviewPicked(_ title: String, frozen: String, discard: (() throws -> Void)? = nil,
                              send: @escaping (String) -> Void) {
        var notice = "发送\(title)到哪些设备？"
        do {
            let list = try choose(frozen, "")
            recipients = try JSONDecoder().decode([Recipient].self, from: Data(list.utf8))
        } catch {
            recipients = []
            notice = error.localizedDescription
            guard discard != nil else { message(notice); return }
        }
        choiceCeiling = frozen
        pendingChoice = send
        pendingDiscard = discard
        for (index, target) in recipients.enumerated() {
            let button = UIButton(type: .system)
            button.tag = index
            button.isSelected = recipients.count == 1
            button.contentHorizontalAlignment = .leading
            button.setTitle("○  " + target.Label, for: .normal)
            button.setTitle("✓  " + target.Label, for: .selected)
            button.accessibilityLabel = target.Label
            button.titleLabel?.numberOfLines = 0
            button.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
            button.addTarget(self, action: #selector(toggleRecipient(_:)), for: .touchUpInside)
            recipientList.addArrangedSubview(button)
        }
        recipientList.isHidden = recipients.isEmpty
        discardBtn.isHidden = discard == nil
        confirmBtn.isEnabled = recipients.count == 1
        choiceBar.isHidden = false
        message(notice)
    }

    private var selectedIDs: [String] {
        recipientList.arrangedSubviews.compactMap {
            guard let button = $0 as? UIButton, button.isSelected else { return nil }
            return recipients[button.tag].ID
        }
    }

    @objc private func toggleRecipient(_ button: UIButton) {
        button.isSelected.toggle()
        confirmBtn.isEnabled = !selectedIDs.isEmpty
    }

    private func clearChoice() {
        pendingChoice = nil
        pendingDiscard = nil
        choiceCeiling = nil
        recipientList.arrangedSubviews.forEach { $0.removeFromSuperview() }
        recipients = []
        recipientList.isHidden = true
        choiceBar.isHidden = true
    }

    @objc private func cancelPicked() {
        clearChoice()
        message("已取消，未发送")
    }

    @objc private func discardPicked() {
        guard let discard = pendingDiscard else { return }
        clearChoice()
        do {
            try discard()
            draftBanner.isHidden = true
            message("已丢弃，未发送")
        } catch { message(error.localizedDescription) }
    }

    @objc private func confirmPicked() {
        let ids = selectedIDs
        guard !ids.isEmpty, let frozen = choiceCeiling, let send = pendingChoice else { return }
        clearChoice()
        do {
            let encoded = try JSONEncoder().encode(ids)
            let narrowed = try choose(frozen, String(decoding: encoded, as: UTF8.self))
            busy = true
            message("正在读取所选文件…")
            send(narrowed)
        } catch { message(error.localizedDescription) }
    }

    func background() {
        devicesVC?.clearSensitiveFields()
        pollTimer?.invalidate()
        pollTimer = nil
        selection = nil
        if pendingChoice != nil { cancelPicked() }
    }

    private func pickFile() {
        guard let s = startChoice() else { return }
        selection = s
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.data], asCopy: false)
        picker.delegate = self
        present(picker, animated: true)
    }

    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        selection = nil
        message("已取消，未发送")
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        let snapshot = selection
        selection = nil
        guard let s = snapshot, let u = urls.first else { message("已取消，未发送"); return }
        reviewPicked("文件「\(u.lastPathComponent)」", frozen: s) { [weak self] narrowed in
            DispatchQueue.global(qos: .userInitiated).async {
                self?.finish(Result { MobileImport.File(name: u.lastPathComponent, url: u, requireGrant: true) }, narrowed)
            }
        }
    }

    private func pickPhoto() {
        guard let s = startChoice() else { return }
        selection = s
        var cfg = PHPickerConfiguration()
        cfg.filter = .images
        cfg.selectionLimit = 1
        cfg.preferredAssetRepresentationMode = .current
        let picker = PHPickerViewController(configuration: cfg)
        picker.delegate = self
        present(picker, animated: true)
    }

    func picker(_ picker: PHPickerViewController, didFinishPicking results: [PHPickerResult]) {
        picker.dismiss(animated: true)
        guard let s = selection else { return }
        selection = nil
        guard let p = results.first?.itemProvider else { message("已取消，未发送"); return }
        reviewPicked("图片「\(p.suggestedName ?? "所选图片")」", frozen: s) { [weak self] narrowed in
            MobileImport.read(p, paste: false) { self?.finish($0, narrowed) }
        }
    }

    func foreground() {
        startPolling()
        refreshState()
        if pendingChoice != nil { return }
        do {
            if let m = try ImportSlot.pending() {
                draftBanner.setTitle("处理其他应用分享的文件：\(m.name)", for: .normal)
                draftBanner.isHidden = false
                message("有待确认的文件：\(m.name)")
            } else {
                draftBanner.isHidden = true
            }
        } catch {
            message(error.localizedDescription)
        }
    }

    @objc private func reviewDraft() {
        guard !busy, selection == nil, pendingChoice == nil else { return }
        do {
            guard let m = try ImportSlot.pending() else {
                draftBanner.isHidden = true
                message("没有待导入文件")
                return
            }
            reviewPicked("「\(m.name)」", frozen: m.ceiling, discard: {
                try ImportSlot.consume(m.id, nil)
            }) { [weak self] narrowed in
                guard let self = self else { return }
                DispatchQueue.global(qos: .userInitiated).async {
                    let text: String
                    do {
                        try ImportSlot.consume(m.id) { meta, file in
                            guard meta.ceiling == m.ceiling else { throw ImportFailure("待导入文件已改变") }
                            try submitMobile(file, narrowed)
                        }
                        text = "已加入本机发送队列"
                    } catch {
                        text = error.localizedDescription
                    }
                    DispatchQueue.main.async {
                        self.busy = false
                        if UIApplication.shared.applicationState == .active { self.foreground() }
                        self.message(text)
                    }
                }
            }
        } catch {
            message(error.localizedDescription)
        }
    }
}

@main final class App: UIResponder, UIApplicationDelegate {
    var window: UIWindow?
    private weak var rootTransfer: TransferViewController?

    func application(_ application: UIApplication, didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        let transfer = TransferViewController()
        rootTransfer = transfer
        let nav = UINavigationController(rootViewController: transfer)
        let w = UIWindow(frame: UIScreen.main.bounds)
        w.rootViewController = nav
        window = w
        w.makeKeyAndVisible()
        return true
    }

    func applicationDidEnterBackground(_ application: UIApplication) {
        SGSuspend()
        rootTransfer?.background()
    }

    func applicationDidBecomeActive(_ application: UIApplication) {
        SGResume()
        rootTransfer?.foreground()
    }

    func applicationWillTerminate(_ application: UIApplication) {
        SGClose()
    }
}
