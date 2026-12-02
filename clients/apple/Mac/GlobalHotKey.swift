import Carbon

// Carbon registers this one chord. It does not observe global typing or need Accessibility access.
final class GlobalHotKey {
    private var handler: EventHandlerRef?
    private var binding: EventHotKeyRef?
    private let action: () -> Void
    init(_ action: @escaping () -> Void) { self.action=action }
    func register() -> OSStatus {
        unregister()
        var type=EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
        let installed=InstallEventHandler(GetApplicationEventTarget(), { _,event,context in
            guard let event=event, let context=context else{return OSStatus(eventNotHandledErr)}
            var id=EventHotKeyID()
            let err=GetEventParameter(event,EventParamName(kEventParamDirectObject),EventParamType(typeEventHotKeyID),nil,numericCast(MemoryLayout<EventHotKeyID>.size),nil,&id)
            guard err==noErr,id.signature==0x53475048,id.id==1 else{return OSStatus(eventNotHandledErr)}
            Unmanaged<GlobalHotKey>.fromOpaque(context).takeUnretainedValue().action()
            return noErr
        },1,&type,Unmanaged.passUnretained(self).toOpaque(),&handler)
        guard installed==noErr else{return installed}
        let result=RegisterEventHotKey(UInt32(kVK_ANSI_S),UInt32(controlKey|shiftKey),EventHotKeyID(signature:0x53475048,id:1),GetApplicationEventTarget(),0,&binding)
        if result != noErr{unregister()};return result
    }
    func unregister(){
        if let b=binding{UnregisterEventHotKey(b);binding=nil}
        if let h=handler{RemoveEventHandler(h);handler=nil}
    }
    deinit{unregister()}
}
