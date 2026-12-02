// Uses a new named pasteboard, never the user's general pasteboard.
import AppKit
@main enum ClipboardTest {
 static func main() throws {
    let pb=NSPasteboard.withUniqueName()
    defer{pb.releaseGlobally()}
    let dir=FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try FileManager.default.createDirectory(at:dir,withIntermediateDirectories:false)
    defer{try? FileManager.default.removeItem(at:dir)}
    func copy(_ name:String)throws{
        let file=dir.appendingPathComponent(name);try Data(name.utf8).write(to:file)
        pb.clearContents();precondition(pb.writeObjects([file as NSURL]))
    }
    var watch=FileClipboard(),names=[String](),warnings=0
    func poll(){watch.poll(pb,warning:{warnings+=1},publish:{names.append($0.lastPathComponent)})}
    try copy("before");watch.baseline(pb);poll();precondition(names.isEmpty)
    try copy("first-after-enable");poll();poll();precondition(names==["first-after-enable"])
    warnings=0;try copy("overwritten");try copy("latest");poll()
    precondition(names==["first-after-enable","latest"] && warnings>0)
    pb.clearContents();pb.setString("do not publish",forType:.string);poll();precondition(names.count==2)
 }
}
