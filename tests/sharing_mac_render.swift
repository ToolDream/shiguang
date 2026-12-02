// macOS command in docs/sharing.md. Test the same pixel renderer as copy/save.
import AppKit

@main enum RenderTest {
    static func main() {
        let size = 40
        let cs = CGColorSpaceCreateDeviceRGB()
        let base = CGContext(data:nil,width:size,height:size,bitsPerComponent:8,bytesPerRow:size*4,space:cs,bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)!
        base.setFillColor(NSColor.white.cgColor);base.fill(CGRect(x:0,y:0,width:size,height:size))
        let source=base.makeImage()!
        let stroke=[CGPoint(x:4,y:20),CGPoint(x:36,y:20)]
        let untouched=renderPNG(source,strokes:[])!
        let marked=renderPNG(source,strokes:[stroke])!
        let a=NSBitmapImageRep(data:untouched)!,b=NSBitmapImageRep(data:marked)!
        precondition(b.pixelsWide==size && b.pixelsHigh==size)
        func green(_ rep:NSBitmapImageRep,_ x:Int,_ y:Int)->CGFloat {rep.colorAt(x:x,y:y)!.usingColorSpace(.deviceRGB)!.greenComponent}
        precondition(green(a,20,20)>0.9 && green(b,20,20)<0.5 && green(b,1,1)>0.9)
        print("macOS render: original dimensions, red mark, unaffected background")
    }
}
