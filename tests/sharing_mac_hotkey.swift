import AppKit
import Carbon
@main enum HotkeyTest {
 static func main(){
    _ = NSApplication.shared
    let a=GlobalHotKey{}, b=GlobalHotKey{}
    precondition(a.register()==noErr,"Test requires the chord to be free initially")
    precondition(b.register() != noErr,"Duplicate registration must report conflict")
    a.unregister();precondition(b.register()==noErr,"Registration should be reusable after teardown");b.unregister()
 }
}
