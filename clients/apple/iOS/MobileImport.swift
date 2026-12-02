import Foundation
import UniformTypeIdentifiers
import Darwin

struct ImportFailure: LocalizedError {
    let errorDescription: String?
    init(_ message: String) { errorDescription = message }
}
enum MobileImport {
    // Provider URLs are borrowed: consume synchronously within loadFileRepresentation,
    // under the document grant/coordinator when applicable.
    struct File {
        let name:String, url:URL
        var requireGrant=false
        func withReader(_ body:(FileHandle,Int64)throws->Void)throws{
            guard url.isFileURL else{throw ImportFailure("不是获准的本地文件")}
            let scoped=url.startAccessingSecurityScopedResource()
            defer{if scoped{url.stopAccessingSecurityScopedResource()}}
            guard !requireGrant || scoped else{throw ImportFailure("没有文件读取授权，请用系统文件选择器")}
            func access(_ u:URL)throws{
                let fd=open(u.path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK)
                guard fd>=0 else{throw ImportFailure("无法打开源文件")}
                let f=FileHandle(fileDescriptor:fd,closeOnDealloc:true)
                defer{try? f.close()}
                var st=stat()
                guard fstat(fd,&st)==0,st.st_mode & S_IFMT == S_IFREG,st.st_size>=0 else{throw ImportFailure("请选择普通文件")}
                try body(f,st.st_size)
            }
            if !requireGrant{try access(url);return}
            var err:NSError?, result:Result<Void,Error>?
            NSFileCoordinator().coordinate(readingItemAt:url,options:.withoutChanges,error:&err){ coordinated in
                result=Result{try access(coordinated)}
            }
            if let err=err{throw err};guard let result=result else{throw ImportFailure("提供方未提供可读文件")};try result.get()
        }
    }
    static func read(_ provider: NSItemProvider, paste: Bool, done: @escaping (Result<File,Error>) -> Void) {
        let types = provider.registeredTypeIdentifiers.compactMap { UTType($0) }
        let fileURL = provider.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier)
        if !fileURL && types.contains(where:{$0.conforms(to:.url)}) {
            done(.failure(ImportFailure("请提供文件本身，而不是网址")));return
        }
        let concrete = types.first(where:{ t in
            t.conforms(to:.data) && !t.conforms(to:.url) && t != .data &&
             (!t.conforms(to:.text) || (!paste && !fileURL && provider.suggestedName != nil))
        })
        if concrete == nil && fileURL {
            provider.loadItem(forTypeIdentifier: UTType.fileURL.identifier, options: nil) { value, error in
                done(Result {
                    if let error = error { throw error }
                    let url = (value as? URL) ?? (value as? Data).flatMap { URL(dataRepresentation: $0, relativeTo: nil) }
                    guard let u = url, u.isFileURL else { throw ImportFailure("提供方未授予普通文件") }
                    return File(name: u.lastPathComponent, url:u, requireGrant:true)
                })
            }
            return
        }
        let binaryFile = provider.suggestedName != nil && !types.contains(where:{$0.conforms(to:.url) || $0.conforms(to:.text)}) && types.contains(.data)
        guard let type = concrete ?? (binaryFile ? UTType.data : nil) else { done(.failure(ImportFailure("请提供图片或文件本身，不接受文本或网址"))); return }
        provider.loadFileRepresentation(forTypeIdentifier: type.identifier) { url, error in
            done(Result {
                if let error = error { throw error }
                guard let u = url else { throw ImportFailure("提供方未授予文件") }
                var name = provider.suggestedName ?? u.lastPathComponent
                if (name as NSString).pathExtension.isEmpty, let ext = type.preferredFilenameExtension { name += "." + ext }
                // The system's temporary representation is valid only inside this callback.
                return File(name: name, url:u)
            })
        }
    }
}

// Shared with the extension, not with the Go spool. One slot, atomic publication,
// no path supplied by an external app is used here. Nothing in this store sends.
enum ImportSlot {
    struct Draft: Codable { let id: UUID; let name, ceiling: String; let created: Date }
    static func root() throws -> URL {
        guard let id = Bundle.main.object(forInfoDictionaryKey:"SGImportGroup") as? String,
              var dir = FileManager.default.containerURL(forSecurityApplicationGroupIdentifier:id)?.appendingPathComponent("ExplicitImport",isDirectory:true) else { throw ImportFailure("分享导入需要主应用和扩展的 App Group 授权") }
        try FileManager.default.createDirectory(at:dir,withIntermediateDirectories:true)
        var v = URLResourceValues(); v.isExcludedFromBackup = true; try dir.setResourceValues(v)
        return dir
    }
    static func ceiling() throws -> String {
        let s = try String(contentsOf: root().appendingPathComponent("recipients"), encoding:.utf8)
        guard s.hasPrefix("{"), s.utf8.count <= 4096 else { throw ImportFailure(s.isEmpty ? "请先打开拾光并完成配对" : s) }
        return s
    }
    private static func locked<T>(_ block:(URL,URL)throws->T) throws -> T {
        let r = try root(), fm = FileManager.default
        let fd = open(r.appendingPathComponent("slot.lock").path,O_RDWR|O_CREAT,0o600)
        guard fd >= 0 else { throw ImportFailure("无法打开临时导入区") }
        defer { close(fd) }
        guard flock(fd,LOCK_EX|LOCK_NB)==0 else { throw ImportFailure("导入区正在使用，请重试") }
        defer { flock(fd,LOCK_UN) }
        let part=r.appendingPathComponent("part"), pending=r.appendingPathComponent("pending")
        if fm.fileExists(atPath:part.path) { try fm.removeItem(at:part) }
        if let attrs=try? fm.attributesOfItem(atPath:pending.path), let date=attrs[.modificationDate] as? Date, Date().timeIntervalSince(date)>86400 { try fm.removeItem(at:pending) }
        return try block(part,pending)
    }
    static func stage(_ file:MobileImport.File,_ ceiling:String)throws {
        guard !file.name.isEmpty,file.name.utf8.count<=200 else { throw ImportFailure("文件名或大小超限") }
        try locked { part,dest in
            let fm=FileManager.default
            guard !fm.fileExists(atPath:dest.path) else {throw ImportFailure("请先回拾光处理上一次导入")}
            try fm.createDirectory(at:part,withIntermediateDirectories:false)
            defer {try? fm.removeItem(at:part)}
            let destFile=part.appendingPathComponent("bytes")
            guard fm.createFile(atPath:destFile.path,contents:nil,attributes:[.protectionKey:FileProtectionType.complete]) else{throw ImportFailure("无法建立暂存文件")}
            try file.withReader{source,length in
                let policy=try JSONSerialization.jsonObject(with:Data(ceiling.utf8)) as? [String:Any]
                if policy?["LAN"] as? Bool != true && length > (32 << 20){throw ImportFailure("公网传输每项最多 32 MiB")}
                let free=try fm.attributesOfFileSystem(forPath:part.path)[.systemFreeSize] as? NSNumber
                guard let capacity=free, length <= capacity.int64Value - (32 << 20) else{throw ImportFailure("暂存空间不足")}
                let out=try FileHandle(forWritingTo:destFile);defer{try? out.close()}
                var before=stat();guard fstat(source.fileDescriptor,&before)==0 else{throw ImportFailure("无法读取源文件信息")}
                var left=length
                while left>0 {
                    try autoreleasepool {
                        guard let chunk=try source.read(upToCount:Int(min(left,65536))),!chunk.isEmpty else{throw ImportFailure("源文件读取中断")}
                        try out.write(contentsOf:chunk);left-=Int64(chunk.count)
                    }
                }
                var after=stat()
                guard fstat(source.fileDescriptor,&after)==0,after.st_size==length, after.st_mtimespec.tv_sec==before.st_mtimespec.tv_sec, after.st_mtimespec.tv_nsec==before.st_mtimespec.tv_nsec else{throw ImportFailure("源文件长度已改变")}
                try out.synchronize();try out.close()
            }
            let m=Draft(id:UUID(),name:file.name,ceiling:ceiling,created:Date())
            try JSONEncoder().encode(m).write(to:part.appendingPathComponent("meta"),options:.completeFileProtection)
            try fm.moveItem(at:part,to:dest)
        }
    }
    private static func meta(_ dest:URL)throws->Draft {
        return try JSONDecoder().decode(Draft.self,from:Data(contentsOf:dest.appendingPathComponent("meta")))
    }
    static func pending()throws->Draft? {
        try locked { _,dest in
            if FileManager.default.fileExists(atPath:dest.path){return try meta(dest)};return nil
        }
    }
    static func consume(_ id:UUID,_ send:((Draft,MobileImport.File)throws->Void)?) throws {
        try locked { _,dest in
            let m=try meta(dest)
            guard id==m.id else {throw ImportFailure("待导入文件已改变，请重新确认")}
            if let send=send {try send(m,MobileImport.File(name:m.name,url:dest.appendingPathComponent("bytes")))}
            try FileManager.default.removeItem(at:dest)
        }
    }
}
