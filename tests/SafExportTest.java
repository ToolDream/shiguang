package org.shiguang.share;

import android.content.*;
import android.content.pm.*;
import android.database.*;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import com.android.internal.content.FileSystemProvider;
import java.io.*;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.*;
import org.junit.*;
import org.junit.rules.TemporaryFolder;
import org.junit.runner.RunWith;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowContentResolver;
import static org.robolectric.Shadows.shadowOf;
import static org.junit.Assert.*;

@RunWith(RobolectricTestRunner.class)
@Config(sdk=28,manifest=Config.NONE)
public class SafExportTest{
    @Rule public TemporaryFolder folder=new TemporaryFolder();
    static final String AUTH=SafExport.LOCAL;
    Context app; Local tree; Uri root,src; File original,inbox;
    byte[] sum; String name="notes.bin";

    // Exercise the Android framework FileSystemProvider's actual creation,
    // rename and deletion on synthetic local storage. No emulator or real grant.
    public static class Local extends FileSystemProvider {
        File dir;String fault="",created;boolean delete=true,rename=true;int publishes;
        @Override public boolean onCreate(){super.onCreate(new String[]{Document.COLUMN_DOCUMENT_ID});return true;}
        @Override public Cursor queryRoots(String[] cols){return new MatrixCursor(cols);}
        @Override protected File getFileForDocId(String id,boolean visible){
            if(id.equals("root"))return dir;
            if(id.contains("/")||id.equals(".."))throw new IllegalArgumentException();
            return new File(dir,id);
        }
        @Override protected String getDocIdForFile(File f){return f.equals(dir)?"root":f.getName();}
        @Override protected Uri buildNotificationUri(String id){return DocumentsContract.buildDocumentUri(AUTH,id);}
        @Override public Cursor queryDocument(String id,String[] cols)throws FileNotFoundException{
            File f=getFileForDocId(id,false);if(!f.exists())throw new FileNotFoundException();
            int flags=f.isDirectory()?Document.FLAG_DIR_SUPPORTS_CREATE:Document.FLAG_SUPPORTS_WRITE;
            if(delete)flags|=Document.FLAG_SUPPORTS_DELETE;if(rename)flags|=Document.FLAG_SUPPORTS_RENAME;
            MatrixCursor c=new MatrixCursor(cols);MatrixCursor.RowBuilder row=c.newRow();
            for(String col:cols)row.add(Document.COLUMN_FLAGS.equals(col)?flags:Document.COLUMN_SIZE.equals(col)?f.length():f.getName());
            return c;
        }
        @Override public String createDocument(String parent,String type,String name)throws FileNotFoundException{
            if(fault.equals("existing-result"))return "notes.bin";
            String id=super.createDocument(parent,type,name);created=id;
            if(!fault.isEmpty()){
                Uri u=DocumentsContract.buildDocumentUriUsingTree(DocumentsContract.buildTreeDocumentUri(AUTH,"root"),id);
                shadowOf(getContext().getContentResolver()).registerOutputStreamSupplier(u,()->{
                    try{return new FilterOutputStream(new FileOutputStream(getFileForDocId(id,false))){
                        int blocks;
                        @Override public void write(byte[] b,int off,int n)throws IOException{
                            if(blocks++==1 && fault.equals("write"))throw new IOException("second block");out.write(b,off,n);
                        }
                        @Override public void flush()throws IOException{if(fault.equals("flush"))throw new IOException("flush");out.flush();}
                        @Override public void close()throws IOException{out.close();if(fault.equals("close"))throw new IOException("close");}
                    };}catch(IOException e){throw new UncheckedIOException(e);}
                });
            }
            return id;
        }
        @Override public String renameDocument(String id,String n)throws FileNotFoundException{publishes++;String result=super.renameDocument(id,n);if(fault.equals("lost-reply"))throw new FileNotFoundException("lost rename reply");return result;}
        @Override public void deleteDocument(String id)throws FileNotFoundException{
            if(fault.equals("delete-fails"))throw new FileNotFoundException();super.deleteDocument(id);
        }
    }
    static ProviderInfo info(String authority,String pkg){
        ProviderInfo p=new ProviderInfo();p.authority=authority;p.packageName=pkg;p.name=Local.class.getName();
        p.grantUriPermissions=true;p.exported=true;p.readPermission=p.writePermission="android.permission.MANAGE_DOCUMENTS";
        p.applicationInfo=new ApplicationInfo();p.applicationInfo.packageName=pkg;p.applicationInfo.flags=ApplicationInfo.FLAG_SYSTEM;
        return p;
    }
    static byte[] hash(File f)throws Exception{
        MessageDigest md=MessageDigest.getInstance("SHA-256");try(InputStream in=new FileInputStream(f)){byte[] buf=new byte[65536];int n;while((n=in.read(buf))!=-1)md.update(buf,0,n);}return md.digest();
    }
    @Before public void setup()throws Exception{
        app=RuntimeEnvironment.getApplication();ProviderInfo p=info(AUTH,"com.android.externalstorage");
        PackageInfo pkg=new PackageInfo();pkg.packageName=p.packageName;pkg.applicationInfo=p.applicationInfo;pkg.providers=new ProviderInfo[]{p};shadowOf(app.getPackageManager()).installPackage(pkg);
        tree=new Local();tree.dir=folder.newFolder();tree.attachInfo(app,p);ShadowContentResolver.registerProviderInternal(AUTH,tree);
        root=DocumentsContract.buildTreeDocumentUri(AUTH,"root");
        InboxProvider provider=new InboxProvider();provider.attachInfo(app,info(InboxProvider.AUTH,app.getPackageName()));ShadowContentResolver.registerProviderInternal(InboxProvider.AUTH,provider);
        String id=String.format("%064x",12);src=InboxProvider.uri(id);
        File parent=new File(app.getFilesDir(),"sharing/in/"+id+"/payload");parent.mkdirs();inbox=new File(parent,name);
        try(OutputStream out=new FileOutputStream(inbox)){byte[] bytes=new byte[65536];for(int i=0;i<32;i++){bytes[0]=(byte)i;out.write(bytes);}}sum=hash(inbox);
        original=new File(tree.dir,name);Files.write(original.toPath(),new byte[]{42});
    }
    void originals()throws Exception{assertArrayEquals(new byte[]{42},Files.readAllBytes(original.toPath()));assertArrayEquals(sum,hash(inbox));}
    @Test public void publishLocal()throws Exception{
        String saved=SafExport.save(app,root,src);
        assertEquals(1,tree.publishes);assertEquals(2,tree.dir.list().length);assertNotEquals(name,saved);
        assertArrayEquals(sum,hash(new File(tree.dir,saved)));originals();
    }
    @Test public void ambiguousResultsNeverDestroyUserFiles()throws Exception{
        tree.fault="existing-result";assertThrows(IOException.class,()->SafExport.save(app,root,src));originals();
        assertEquals(1,tree.dir.list().length);assertEquals(0,tree.publishes);
        tree.fault="lost-reply";assertThrows(IOException.class,()->SafExport.save(app,root,src));originals();
        assertEquals(2,tree.dir.list().length);for(File f:tree.dir.listFiles())if(!f.equals(original))assertArrayEquals(sum,hash(f));
    }
    @Test public void largeLocalExport()throws Exception{
        Assume.assumeTrue("set SG_SAF_LARGE=1 (1 GiB free temp disk)", "1".equals(System.getenv("SG_SAF_LARGE")));
        assertTrue(tree.dir.getUsableSpace()>1L<<30);assertTrue(inbox.getUsableSpace()>1L<<30);
        try(OutputStream out=new FileOutputStream(inbox)){byte[] b=new byte[65536];for(int i=0;i<257*16+1;i++){b[0]=(byte)i;out.write(b);}}
        sum=hash(inbox);String saved=SafExport.save(app,root,src);File result=new File(tree.dir,saved);
        assertEquals(269549568L,result.length());assertArrayEquals(sum,hash(result));originals();assertEquals(2,tree.dir.list().length);
        System.out.println("SAF local export: "+result.length()+" bytes, both SHA-256 equal, JVM heap limit "+Runtime.getRuntime().maxMemory());
    }
    @Test public void failuresNeverPublish()throws Exception{
        for(String failure:new String[]{"write","flush","close"})for(boolean delete:new boolean[]{false,true}){
            tree.fault=failure;tree.delete=delete;
            IOException e=assertThrows(IOException.class,()->SafExport.save(app,root,src));
            assertEquals(e.getMessage(),0,tree.publishes);originals();
            File part=new File(tree.dir,tree.created);
            if(delete){assertFalse(part.exists());assertTrue(e.getMessage(),e.getMessage().contains("已清理"));}
            else{assertTrue(part.exists());assertTrue(e.getMessage(),e.getMessage().contains("未完成"));
                 if(failure.equals("write"))assertEquals(65536,part.length());assertTrue(part.delete());}
        }
    }
    @Test public void rejectUnknownProviderAndNoRename()throws Exception{
        Uri other=DocumentsContract.buildTreeDocumentUri("cloud.provider","root");
        assertThrows(IOException.class,()->SafExport.save(app,other,src));assertNull(tree.created);
        tree.rename=false;tree.fault="delete-fails";
        IOException e=assertThrows(IOException.class,()->SafExport.save(app,root,src));
        assertTrue(e.getMessage(),e.getMessage().contains("未完成"));assertEquals(0,new File(tree.dir,tree.created).length());assertEquals(0,tree.publishes);originals();
    }
}
