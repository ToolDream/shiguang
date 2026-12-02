import UIKit

@objc(ShareView) final class ShareView: UIViewController {
    private let label = UILabel(), save = UIButton(type:.system)
    private var ceiling:String?, provider:NSItemProvider?, finished=false
    override func viewDidLoad(){
        super.viewDidLoad();view.backgroundColor = .systemBackground
        label.numberOfLines=0;label.text="只暂存一个图片或文件，不会在后台发送。回到拾光后确认发送。"
        save.setTitle("暂存到拾光",for:.normal);save.addTarget(self,action:#selector(stage),for:.touchUpInside)
        let cancel=UIButton(type:.system);cancel.setTitle("取消",for:.normal);cancel.addTarget(self,action:#selector(stop),for:.touchUpInside)
        let stack=UIStackView(arrangedSubviews:[label,save,cancel]);stack.axis = .vertical;stack.spacing=12
        view.addSubview(stack);stack.translatesAutoresizingMaskIntoConstraints=false
        NSLayoutConstraint.activate([stack.centerYAnchor.constraint(equalTo:view.centerYAnchor),stack.leadingAnchor.constraint(equalTo:view.layoutMarginsGuide.leadingAnchor),stack.trailingAnchor.constraint(equalTo:view.layoutMarginsGuide.trailingAnchor)])
        do{
            // Capture before loading any representation or waiting for the user's tap.
            ceiling=try ImportSlot.ceiling()
            let inputs=(extensionContext?.inputItems as? [NSExtensionItem] ?? []).flatMap{$0.attachments ?? []}
            guard inputs.count==1 else {throw ImportFailure("请一次分享一个文件")}
            provider=inputs[0]
        }catch{label.text=error.localizedDescription;save.isEnabled=false}
    }
    @objc private func stop(){finished=true;extensionContext?.cancelRequest(withError:CocoaError(.userCancelled))}
    @objc private func stage(){
        guard let p=provider,let s=ceiling,!finished else{return};save.isEnabled=false;view.isUserInteractionEnabled=false
        MobileImport.read(p,paste:false){result in
            // A temporary representation must be consumed before this callback returns.
            let stored=Result{try ImportSlot.stage(result.get(),s)}
            DispatchQueue.main.async{
                guard !self.finished else{return}
                do{try stored.get();self.finished=true;self.label.text="已暂存，请回到拾光确认发送"
                    self.extensionContext?.completeRequest(returningItems:nil,completionHandler:nil)
                }catch{self.label.text=error.localizedDescription;self.save.isEnabled=true;self.view.isUserInteractionEnabled=true}
            }
        }
    }
}
