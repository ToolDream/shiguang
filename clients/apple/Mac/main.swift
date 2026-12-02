import AppKit
import CoreGraphics
import ImageIO

private func alert(_ text:String) {
    let a=NSAlert();a.messageText=text;a.addButton(withTitle:"好");a.runModal()
}
private final class Drawing: NSView {
    let image:CGImage
    var strokes=[[CGPoint]]()
    init(_ image:CGImage){self.image=image;super.init(frame:.zero)}
    required init?(coder:NSCoder){fatalError()}
    private var scale:CGFloat{min(bounds.width/CGFloat(image.width),bounds.height/CGFloat(image.height))}
    private var origin:CGPoint{CGPoint(x:(bounds.width-CGFloat(image.width)*scale)/2,y:(bounds.height-CGFloat(image.height)*scale)/2)}
    private func point(_ e:NSEvent)->CGPoint{
        let p=convert(e.locationInWindow,from:nil)
        return CGPoint(x:min(CGFloat(image.width),max(0,(p.x-origin.x)/scale)),y:min(CGFloat(image.height),max(0,(p.y-origin.y)/scale)))
    }
    override func mouseDown(with e:NSEvent){strokes.append([point(e)]);needsDisplay=true}
    override func mouseDragged(with e:NSEvent){guard !strokes.isEmpty else{return};strokes[strokes.count-1].append(point(e));needsDisplay=true}
    override func draw(_ rect:NSRect){
        NSColor.windowBackgroundColor.setFill();bounds.fill()
        guard let ctx=NSGraphicsContext.current?.cgContext else{return}
        ctx.saveGState();ctx.translateBy(x:origin.x,y:origin.y);ctx.scaleBy(x:scale,y:scale)
        paint(ctx,image:image,strokes:strokes);ctx.restoreGState()
    }
}
private final class Editor:NSWindowController {
    let drawing:Drawing
    init(_ image:CGImage){
        drawing=Drawing(image)
        let win=NSWindow(contentRect:NSRect(x:0,y:0,width:780,height:520),styleMask:[.titled,.closable,.resizable],backing:.buffered,defer:false)
        super.init(window:win);win.title="截图标注 · 拖动绘制红线";win.isReleasedWhenClosed=false;win.minSize=NSSize(width:430,height:280)
        let root=NSStackView();root.orientation = .vertical;root.spacing=8;root.edgeInsets=NSEdgeInsets(top:8,left:8,bottom:8,right:8)
        win.contentView=root;root.addArrangedSubview(drawing);drawing.widthAnchor.constraint(equalTo:root.widthAnchor,constant:-16).isActive=true
        let bar=NSStackView();bar.orientation = .horizontal
        for (name,action) in [("撤销",#selector(undoStroke)),("取消",#selector(cancel)),("另存 PNG…",#selector(save)),("复制",#selector(copyPNG))] {
            let b=NSButton(title:name,target:self,action:action);bar.addArrangedSubview(b)
        }
        root.addArrangedSubview(bar);win.center()
    }
    required init?(coder:NSCoder){fatalError()}
    @objc func undoStroke(){if !drawing.strokes.isEmpty{drawing.strokes.removeLast();drawing.needsDisplay=true}}
    @objc func cancel(){close()}
    private func png()->Data?{let b=renderPNG(drawing.image,strokes:drawing.strokes);if b==nil{alert("无法编码此截图，请缩小选区重试。")};return b}
    private func done(_ b:Data){
        if SGActive() != 0{b.withUnsafeBytes{SGPNG($0.baseAddress,b.count)}}
        close()
    }
    @objc func copyPNG(){guard let b=png() else{return};let pb=NSPasteboard.general;pb.clearContents()
        guard pb.setData(b,forType:.png) else{alert("无法复制，标注仍保留。");return};done(b)
    }
    @objc func save(){let picker=NSSavePanel();picker.nameFieldStringValue="拾光截图.png";guard picker.runModal() == .OK,let url=picker.url,let b=png() else{return}
        do{try b.write(to:url,options:.withoutOverwriting);url.path.withCString{SGFile($0)};close()}catch{alert("未覆盖目标文件。请选择未使用的名称。")}
    }
}
private final class Desktop:NSObject,NSApplicationDelegate {
    var item:NSStatusItem!, timer:Timer?,editor:Editor?,task:Process?,transferWindow:TransferWindowController?
    var fileClipboard=FileClipboard(),active=false
    lazy var hotkey=GlobalHotKey{[weak self] in self?.capture()}
    func applicationDidFinishLaunching(_ n:Notification){
        item=NSStatusBar.system.statusItem(withLength:NSStatusItem.variableLength)
        item.button?.title="拾光";let menu=NSMenu()
        for (title,action) in [("区域截图…",#selector(capture)),("传输…",#selector(openTransfer)),("退出拾光",#selector(quit))] {
            let e=NSMenuItem(title:title,action:action,keyEquivalent:"");e.target=self;menu.addItem(e)
        };item.menu=menu
        let registered=hotkey.register()==0
        menu.items.first?.title=registered ? "区域截图…（⌃⇧S）":"区域截图…（全局快捷键不可用）"
        item.button?.toolTip=registered ? "拾光 · Ctrl+Shift+S 截图":"Ctrl+Shift+S 注册失败或已占用，点菜单仍可截图"
        let poll=Timer(timeInterval:0.15,repeats:true){[weak self] _ in self?.clipboard()}
        timer=poll;RunLoop.main.add(poll,forMode:.common)
    }
    @objc func openTransfer(){
        guard SGNative("") != 0 else{alert("无法打开本机共享存储");return}
        if transferWindow == nil { transferWindow = TransferWindowController() }
        transferWindow?.presentTransfer()
    }
    func clipboard(){
        if SGNeedsBaseline() != 0 {fileClipboard.baseline(.general);_ = SGActivateAfterBaseline()}
        let now=SGActive() != 0
        if active != now {
            active=now
            item.button?.title=now ? "拾光 · 共享中":"拾光"
            if let menu = item.menu, menu.items.count > 1 {
                menu.items[1].title = now ? "传输（共享中）…" : "传输…"
            }
        }
        guard now else{return}
        fileClipboard.poll(.general,warning:{SGClipboardWarning()},publish:{url in url.path.withCString{SGFile($0)}})
    }
    @objc func capture(){
        guard task==nil else{return}
        if let w=editor?.window,w.isVisible{NSApp.activate(ignoringOtherApps:true);w.makeKeyAndOrderFront(nil);return}
        if !CGPreflightScreenCaptureAccess() && !CGRequestScreenCaptureAccess(){alert("请在系统设置 → 隐私与安全性 → 屏幕录制中允许拾光，然后重新打开应用。");return}
        do{
            let dir=FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString,isDirectory:true)
            try FileManager.default.createDirectory(at:dir,withIntermediateDirectories:false,attributes:[.posixPermissions:0o700])
            let out=dir.appendingPathComponent("capture.png"),p=Process();task=p;p.executableURL=URL(fileURLWithPath:"/usr/sbin/screencapture");p.arguments=["-i","-x","-t","png",out.path]
            p.terminationHandler={ [weak self] proc in DispatchQueue.main.async{
                defer{try? FileManager.default.removeItem(at:dir)};guard let self=self else{return};self.task=nil
                guard proc.terminationStatus==0,let source=CGImageSourceCreateWithURL(out as CFURL,nil),let image=CGImageSourceCreateImageAtIndex(source,0,nil) else{return}
                self.editor=Editor(image);NSApp.activate(ignoringOtherApps:true);self.editor?.showWindow(nil)
            }}
            do{try p.run()}catch{task=nil;try? FileManager.default.removeItem(at:dir);throw error}
        }catch{alert("无法开始区域截图："+error.localizedDescription)}
    }
    @objc func quit(){NSApp.terminate(nil)}
    func applicationWillTerminate(_ n:Notification){timer?.invalidate();hotkey.unregister();if task?.isRunning==true{task?.terminate()};SGClose()}
}
private let desktop=Desktop()
let app=NSApplication.shared
app.setActivationPolicy(.accessory);app.delegate=desktop;app.run()
