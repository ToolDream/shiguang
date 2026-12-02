package org.shiguang.share;
import java.io.*;
final class DocumentCopy {
 interface Check { void before(long bytes) throws IOException; }
 static long copy(InputStream source,OutputStream destination,Check check)throws IOException{
    byte[] buf=new byte[64*1024];long total=0;int n;
    while((n=source.read(buf))!=-1){
        if(n==0||Long.MAX_VALUE-total<n)throw new IOException("文件流长度无效");
        total+=n;if(check!=null)check.before(total);destination.write(buf,0,n);
    }
    return total;
 }
}
