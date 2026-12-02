import AppKit

func paint(_ ctx: CGContext, image: CGImage, strokes: [[CGPoint]]) {
    ctx.draw(image, in: CGRect(x:0,y:0,width:image.width,height:image.height))
    ctx.setStrokeColor(CGColor(red:0.92,green:0.12,blue:0.16,alpha:1))
    ctx.setLineWidth(max(3,CGFloat(image.width)/350))
    ctx.setLineCap(.round);ctx.setLineJoin(.round)
    for points in strokes where !points.isEmpty {
        ctx.beginPath();ctx.move(to:points[0])
        for pt in points.dropFirst(){ctx.addLine(to:pt)}
        if points.count==1{ctx.addLine(to:CGPoint(x:points[0].x+0.01,y:points[0].y))}
        ctx.strokePath()
    }
}
func renderPNG(_ image: CGImage, strokes: [[CGPoint]]) -> Data? {
    guard let ctx=CGContext(data:nil,width:image.width,height:image.height,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue) else{return nil}
    paint(ctx,image:image,strokes:strokes)
    guard let out=ctx.makeImage() else{return nil}
    return NSBitmapImageRep(cgImage:out).representation(using:.png,properties:[:])
}
