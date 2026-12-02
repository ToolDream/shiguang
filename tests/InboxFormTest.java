package org.shiguang.share;

import android.os.Looper;
import android.text.method.PasswordTransformationMethod;
import android.view.*;
import android.widget.*;
import org.junit.*;
import org.junit.runner.RunWith;
import org.robolectric.*;
import org.robolectric.annotation.*;
import static org.junit.Assert.*;
import java.lang.reflect.*;
import java.util.concurrent.*;

@RunWith(RobolectricTestRunner.class)
@Config(sdk={28,35}, manifest=Config.NONE, shadows=InboxFormTest.Native.class,
        instrumentedPackages={"org.shiguang.share"})
public class InboxFormTest {
    @Implements(InboxActivity.class)
    public static class Native extends org.robolectric.shadows.ShadowActivity {
        static CountDownLatch waiting, release;
        static String choices, submitted;
        @Implementation protected static String choose(String frozen, String ids) {
            if (ids.isEmpty()) return choices;
            submitted = frozen + ":" + ids;
            return "授权改变，未发送"; // stop before the provider is opened
        }
        @Implementation protected static void __staticInitializer__() {}
        @Implementation protected static String state() { return null; }
        @Implementation protected static String control(String json) {
            if (json.contains("older")) {
                waiting.countDown();
                try { if (!release.await(4, TimeUnit.SECONDS)) throw new AssertionError("callback timeout"); }
                catch (InterruptedException e) { throw new AssertionError(e); }
            }
            return "{\"ok\":true,\"permit\":\"" + (json.contains("older")?"old":"new") + "\"}";
        }
    }

    InboxActivity app;
    EditText key, permit;
    Spinner mode;
    Object field(String name) throws Exception {
        Field f = InboxActivity.class.getDeclaredField(name); f.setAccessible(true); return f.get(app);
    }
    void call(String name) throws Exception {
        Method m = InboxActivity.class.getDeclaredMethod(name); m.setAccessible(true); m.invoke(app);
    }
    @Before public void open() throws Exception {
        app = Robolectric.buildActivity(InboxActivity.class).get();
        call("buildUI");
        key = (EditText)field("keyInput"); permit = (EditText)field("permitOutput");
        mode = (Spinner)field("modeSpinner");
    }
    Button button(View v, String title) {
        if (v instanceof Button && title.contentEquals(((Button)v).getText())) return (Button)v;
        if (v instanceof ViewGroup) for (int i=0; i<((ViewGroup)v).getChildCount(); i++) {
            Button child=button(((ViewGroup)v).getChildAt(i), title); if(child!=null)return child;
        }
        return null;
    }
    void pending(String choices) throws Exception {
        Native.choices = choices; Native.submitted = null;
        for (String key : new String[]{"resumed", "incoming", "ceiling"}) {
            Field f=InboxActivity.class.getDeclaredField(key); f.setAccessible(true);
            f.set(app,key.equals("resumed") ? Boolean.TRUE : key.equals("incoming") ?
                android.net.Uri.parse("content://provider/file") : "frozen");
        }
        call("confirm");
    }
    @Test public void chooseOnlyCheckedRecipients() throws Exception {
        String a="{\"ID\":\"abc\",\"Label\":\"电脑 · 1111\"}";
        String b="{\"ID\":\"def\",\"Label\":\"电脑 · 2222\"}";
        pending("["+a+","+b+"]");
        android.app.AlertDialog dialog=(android.app.AlertDialog)field("confirmDialog");
        ListView list=dialog.getListView();
        assertNotNull("confirmation has editable destinations",list);
        Button send=dialog.getButton(-1);
        assertFalse(send.isEnabled());
        assertEquals("电脑 · 2222",list.getAdapter().getItem(1));
        list.performItemClick(null,0,0); assertTrue(send.isEnabled());
        list.performItemClick(null,0,0); assertFalse(send.isEnabled());
        list.performItemClick(null,1,1); send.performClick();
        Shadows.shadowOf(Looper.getMainLooper()).idle();
        assertEquals("frozen:[\"def\"]",Native.submitted);
        pending("["+a+"]");
        dialog=(android.app.AlertDialog)field("confirmDialog");
        assertTrue(dialog.getButton(-1).isEnabled());
        dialog.cancel(); Shadows.shadowOf(Looper.getMainLooper()).idle();
        assertNull(Native.submitted); assertNull(field("incoming"));
    }

    @Test public void secretHiddenUnlessExplicitlyRevealed() throws Exception {
        key.getText().replace(0,0,"pasted-secret");
        assertTrue("masked after paste", key.getTransformationMethod() instanceof PasswordTransformationMethod);
        Button toggle=button((View)field("devicesScreen"), "显示/隐藏");
        toggle.performClick(); assertFalse(key.getTransformationMethod() instanceof PasswordTransformationMethod);
        toggle.performClick(); assertTrue(key.getTransformationMethod() instanceof PasswordTransformationMethod);
        toggle.performClick();
        mode.getOnItemSelectedListener().onItemSelected(mode,null,2,2);
        assertTrue("mode change remasks", key.getTransformationMethod() instanceof PasswordTransformationMethod);
        call("generateSharedKey");
        assertTrue("generation is not reveal", key.getTransformationMethod() instanceof PasswordTransformationMethod);
        open(); assertTrue("new screen masked", key.getTransformationMethod() instanceof PasswordTransformationMethod);
    }
    @Test public void receivedImageRowShowsThumbnail() throws Exception {
        String id = new String(new char[64]).replace('\0','a');
        java.io.File dir = new java.io.File(app.getFilesDir(),"sharing/in/"+id+"/payload");
        dir.mkdirs();
        byte[] png = java.util.Base64.getDecoder().decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8j0HwAFBwICQ13JXAAAAABJRU5ErkJggg==");
        java.nio.file.Files.write(new java.io.File(dir,"test.png").toPath(),png);
        TransferModel.InboxItem item = new TransferModel.InboxItem(id,"test.png",png.length,0);
        Method m = InboxActivity.class.getDeclaredMethod("buildFeedRow", TransferModel.FeedEntry.class); m.setAccessible(true);
        ViewGroup row = (ViewGroup)m.invoke(app,TransferModel.FeedEntry.ofInbox(item));
        ImageView tile = (ImageView)row.getChildAt(0);
        for(int i=0;i<60 && !(tile.getDrawable() instanceof android.graphics.drawable.BitmapDrawable);i++) {
            Thread.sleep(10); Shadows.shadowOf(Looper.getMainLooper()).idle();
        }
        assertTrue("image receipt uses a decoded tile", tile.getDrawable() instanceof android.graphics.drawable.BitmapDrawable);
    }
    @Test public void modeRoundTripRejectsPreviousPermit() throws Exception {
        mode.setSelection(2); key.setText("older");
        Native.waiting=new CountDownLatch(1); Native.release=new CountDownLatch(1);
        call("derivePermit"); assertTrue(Native.waiting.await(2,TimeUnit.SECONDS));
        mode.setSelection(1); mode.getOnItemSelectedListener().onItemSelected(mode,null,1,1);
        mode.setSelection(2); mode.getOnItemSelectedListener().onItemSelected(mode,null,2,2);
        Native.release.countDown(); drainControl();
        assertEquals("", permit.getText().toString());
    }
    @Test public void imageDecodeIsBoundedAndMissingFilesFallBack() throws Exception {
        assertNull(InboxActivity.thumbnail(null));
        assertNull(InboxProvider.receivedFile(app.getFilesDir(),"../out"));
        java.io.File f = new java.io.File(app.getCacheDir(),"preview.png");
        android.graphics.Bitmap original = android.graphics.Bitmap.createBitmap(1024,512,android.graphics.Bitmap.Config.ARGB_8888);
        try (java.io.OutputStream out=new java.io.FileOutputStream(f)) {
            assertTrue(original.compress(android.graphics.Bitmap.CompressFormat.PNG,100,out));
        }
        android.graphics.Bitmap small = InboxActivity.thumbnail(f);
        assertNotNull(small);
        assertTrue(small.getWidth() <= 192 && small.getHeight() <= 192);
        org.robolectric.shadows.ShadowBitmapFactory.setAllowInvalidImageData(false);
        java.nio.file.Files.write(f.toPath(), new byte[]{1,2,3});
        assertNull(InboxActivity.thumbnail(f));
        try (java.io.RandomAccessFile big=new java.io.RandomAccessFile(f,"rw")) { big.setLength(33L*1024*1024); }
        assertNull(InboxActivity.thumbnail(f));
    }
    @Test public void ordinaryReceiptDoesNotScheduleAPreview() throws Exception {
        TransferModel.InboxItem item = new TransferModel.InboxItem(new String(new char[64]).replace('\0','b'),"ordinary.txt",8,0);
        Method m = InboxActivity.class.getDeclaredMethod("buildFeedRow", TransferModel.FeedEntry.class); m.setAccessible(true);
        ViewGroup row = (ViewGroup)m.invoke(app,TransferModel.FeedEntry.ofInbox(item));
        assertFalse(((ImageView)row.getChildAt(0)).getDrawable() instanceof android.graphics.drawable.BitmapDrawable);
        assertEquals(0L, ((java.util.concurrent.ThreadPoolExecutor)field("previews")).getTaskCount());
    }
    void drainControl() throws Exception {
        for(Thread t:Thread.getAllStackTraces().keySet()) if ("拾光控制操作".equals(t.getName())) t.join(3000);
        Shadows.shadowOf(Looper.getMainLooper()).idle();
    }
    @Test public void stalePermitCannotReplaceNewerResult() throws Exception {
        mode.setSelection(2);
        Native.waiting=new CountDownLatch(1); Native.release=new CountDownLatch(1);
        key.setText("older"); call("derivePermit");
        assertTrue(Native.waiting.await(2,TimeUnit.SECONDS));
        try {
            key.setText("newer"); call("derivePermit");
            for(int i=0;i<100 && permit.length()==0;i++) { Thread.sleep(10); Shadows.shadowOf(Looper.getMainLooper()).idle(); }
            assertEquals("new", permit.getText().toString());
        } finally { Native.release.countDown(); }
        // Join the production workers so the stale reply is definitely in the UI queue.
        drainControl();
        assertEquals("stale reply", "new", permit.getText().toString());
    }
}
