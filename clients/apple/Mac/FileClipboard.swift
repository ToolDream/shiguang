import AppKit
struct FileClipboard {
    private var last:Int?
    mutating func baseline(_ pb:NSPasteboard){last=pb.changeCount}
    mutating func poll(_ pb:NSPasteboard,warning:()->Void,publish:(URL)->Void){
        let count=pb.changeCount
        guard let previous=last,count != previous else{return}
        last=count
        if count-previous>1{warning()}
        guard pb.types?.contains(.fileURL)==true else{return}
        guard let urls=pb.readObjects(forClasses:[NSURL.self],options:[.urlReadingFileURLsOnly:true]) as? [URL], !urls.isEmpty else{warning();return}
        guard pb.changeCount==count else{warning();return}
        for url in urls.prefix(32) where url.isFileURL {
            do{
                let values=try url.resourceValues(forKeys:[.volumeIsLocalKey])
                if values.volumeIsLocal==true{publish(url)}else if values.volumeIsLocal==nil{warning()}
            }catch{warning()}
        }
    }
}
