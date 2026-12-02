package org.shiguang.share;
import android.content.*;
import android.database.*;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.webkit.MimeTypeMap;
import java.io.*;
import java.util.Locale;

// Only explicitly granted, read-only item URIs; no enumeration or user paths.
public final class InboxProvider extends ContentProvider {
    static final String AUTH="org.shiguang.share.inbox";
    static Uri uri(String id){return new Uri.Builder().scheme("content").authority(AUTH).appendPath(id).build();}
    @Override public boolean onCreate(){return true;}
    private File item(Uri uri){
        String id=uri.getLastPathSegment();
        if(!AUTH.equals(uri.getAuthority()) || uri.getPathSegments().size()!=1)return null;
        return receivedFile(getContext().getFilesDir(), id);
    }
    static File receivedFile(File filesDir, String id){
        if(id==null || !id.matches("[0-9a-f]{64}"))return null;
        File parent=new File(filesDir,"sharing/in/"+id+"/payload");
        File[] files=parent.listFiles();
        if(files==null || files.length!=1 || !files[0].isFile())return null;
        if(System.currentTimeMillis()-files[0].lastModified()>7L*24*3600*1000)return null;
        return files[0];
    }
    @Override public String getType(Uri u){
        File f=item(u);if(f==null)return null;String n=f.getName();int i=n.lastIndexOf('.');
        String type=i<0?null:MimeTypeMap.getSingleton().getMimeTypeFromExtension(n.substring(i+1).toLowerCase(Locale.ROOT));
        return type==null?"application/octet-stream":type;
    }
    @Override public Cursor query(Uri u,String[] cols,String where,String[] args,String order){
        File f=item(u);if(f==null)return null;if(cols==null)cols=new String[]{OpenableColumns.DISPLAY_NAME,OpenableColumns.SIZE};
        MatrixCursor c=new MatrixCursor(cols);MatrixCursor.RowBuilder row=c.newRow();
        for(String col:cols)row.add(OpenableColumns.DISPLAY_NAME.equals(col)?f.getName():OpenableColumns.SIZE.equals(col)?Long.valueOf(f.length()):null);
        return c;
    }
    @Override public ParcelFileDescriptor openFile(Uri u,String mode)throws FileNotFoundException{
        File f=item(u);if(!"r".equals(mode)||f==null)throw new FileNotFoundException();return ParcelFileDescriptor.open(f,ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Uri insert(Uri u,ContentValues v){throw new UnsupportedOperationException();}
    @Override public int delete(Uri u,String w,String[] a){throw new UnsupportedOperationException();}
    @Override public int update(Uri u,ContentValues v,String w,String[] a){throw new UnsupportedOperationException();}
}
