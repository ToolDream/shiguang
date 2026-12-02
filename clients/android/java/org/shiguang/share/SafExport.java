package org.shiguang.share;

import android.content.*;
import android.content.pm.*;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.OpenableColumns;
import java.io.*;
import java.util.UUID;

// A SAF rename flag alone says nothing about atomic publication in a cloud provider.
// Use the system local-files provider (same-directory filesystem rename) only.
final class SafExport {
    static final String LOCAL="com.android.externalstorage.documents";
    private static final class Info {
        final String name;
        final int flags;
        final long size;
        Info(ContentResolver r,Uri u)throws IOException{
            try(Cursor c=r.query(u,new String[]{Document.COLUMN_DISPLAY_NAME,Document.COLUMN_FLAGS,Document.COLUMN_SIZE},android.os.Bundle.EMPTY,null)){
                if(c==null||!c.moveToFirst())throw new IOException("无法核实目录或文档");
                name=c.getString(0);flags=c.getInt(1);size=c.isNull(2)?-1:c.getLong(2);
            }
        }
        boolean has(int f){return (flags&f)==f;}
    }
    static String save(Context context,Uri tree,Uri source)throws IOException{
        ContentResolver r=context.getContentResolver();
        if(!"content".equals(tree.getScheme())||!LOCAL.equals(tree.getAuthority())||!DocumentsContract.isTreeUri(tree))
            throw new IOException("请选择系统「内部存储」或本机存储卡里的文件夹，不支持云盘或第三方位置");
        ProviderInfo provider=context.getPackageManager().resolveContentProvider(LOCAL,0);
        if(provider==null||!"com.android.externalstorage".equals(provider.packageName)||
           (provider.applicationInfo.flags&ApplicationInfo.FLAG_SYSTEM)==0)throw new IOException("无法确认系统本机文件提供方");
        Uri dir=DocumentsContract.buildDocumentUriUsingTree(tree,DocumentsContract.getTreeDocumentId(tree));
        if(!new Info(r,dir).has(Document.FLAG_DIR_SUPPORTS_CREATE))throw new IOException("此文件夹不允许新建文件");
        String name;long length;
        try(Cursor c=r.query(source,new String[]{OpenableColumns.DISPLAY_NAME,OpenableColumns.SIZE},null,null,null)){
            if(c==null||!c.moveToFirst()||c.isNull(1))throw new IOException("收件文件已不可用");
            name=c.getString(0);length=c.getLong(1);
            if(name==null||name.isEmpty()||length<0)throw new IOException("收件信息无效");
        }
        String marker="拾光-未完成-"+UUID.randomUUID()+".part";
        Uri part;
        try{part=DocumentsContract.createDocument(r,dir,"application/octet-stream",marker);}
        catch(IOException|RuntimeException e){throw new IOException("未确认创建临时文件；请检查目录是否留有「"+marker+"」。",e);}
        if(part==null)throw new IOException("未确认创建临时文件；请检查目录是否留有「"+marker+"」。");
        boolean published=false;
        try{
            Info info=new Info(r,part);
            if(!isMarker(info.name,marker)||!info.has(Document.FLAG_SUPPORTS_WRITE|Document.FLAG_SUPPORTS_RENAME))
                throw new IOException("无法安全写入或发布，请改选本机文件夹");
            try(InputStream in=r.openInputStream(source);OutputStream out=r.openOutputStream(part,"w")){
                if(in==null||out==null)throw new IOException("无法打开文件流");
                if(DocumentCopy.copy(in,out,n->{if(n>length)throw new IOException("超过原收件长度");})!=length)throw new IOException("收件长度已改变");
                out.flush();
                if(out instanceof FileOutputStream)((FileOutputStream)out).getFD().sync();
            } // including provider close errors, before the final name can exist
            if(new Info(r,part).size!=length)throw new IOException("提供方未保存完整内容");
            // No user-supplied destination URI. Keep the extension and use a fresh
            // name (independent of the visible marker), even if other apps export concurrently.
            int dot=name.lastIndexOf('.');
            if(dot<=0)dot=name.length();
            String target=name.substring(0,dot)+"-"+UUID.randomUUID()+name.substring(dot);
            Uri complete=DocumentsContract.renameDocument(r,part,target);
            if(complete==null)throw new IOException("提供方未确认重命名");
            published=true;
            Info finalInfo=new Info(r,complete);
            if(finalInfo.size!=length||!target.equals(finalInfo.name))throw new IOException("请检查目录，无法确认最终文件");
            return finalInfo.name;
        }catch(IOException|RuntimeException failure){
            // Recheck identity even on an ambiguous rename result. Never remove
            // a final name, a selected user document, or anything we didn't create.
            if(!published){
                boolean removed=false;
                try{
                    Info info=new Info(r,part);
                    removed=isMarker(info.name,marker)&&info.has(Document.FLAG_SUPPORTS_DELETE)
                            &&DocumentsContract.deleteDocument(r,part);
                }catch(IOException|RuntimeException ignored){/* cannot prove removal */}
                if(removed)throw new IOException("保存失败，临时文件已清理："+failure.getMessage(),failure);
            }
            throw new IOException("未确认保存，请检查所选目录；若有「"+marker+"」开头的临时文件，可手动移除。"+failure.getMessage(),failure);
        }
    }
    private static boolean isMarker(String name,String marker){return marker.equals(name)||(name!=null&&name.startsWith(marker+"."));}
}
