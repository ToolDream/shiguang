package org.shiguang.share;

import android.content.ClipData;
import android.content.ContentResolver;
import java.io.*;
import org.robolectric.RuntimeEnvironment;
import static org.robolectric.Shadows.shadowOf;
import android.net.Uri;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;
import static org.junit.Assert.*;

@RunWith(RobolectricTestRunner.class)
@Config(sdk=28,manifest=Config.NONE)
public final class ClipboardFileTest {
    private ClipData uri(String type,String url) {
        return new ClipData("test",new String[]{type},new ClipData.Item(Uri.parse(url)));
    }
    @Test public void textDocumentsAreUris() throws Exception {
        ContentResolver resolver=RuntimeEnvironment.getApplication().getContentResolver();
        for(String[] file:new String[][]{{"text/plain","note.txt"},{"text/html","page.html"}}){
            String url="content://test.documents/"+file[1];
            Uri selected=ClipboardFile.single(uri(file[0],url));assertEquals(Uri.parse(url),selected);
            byte[] bytes={0,10,-1,65};
            shadowOf(resolver).registerInputStreamSupplier(selected,()->new ByteArrayInputStream(bytes));
            ByteArrayOutputStream out=new ByteArrayOutputStream();
            try(InputStream in=resolver.openInputStream(selected)){DocumentCopy.copy(in,out,null);}
            assertArrayEquals(bytes,out.toByteArray());
            shadowOf(resolver).registerInputStreamSupplier(selected,()->{throw new SecurityException("revoked");});
            assertThrows(SecurityException.class,()->resolver.openInputStream(selected));
        }
    }
    @Test public void neverCoerceTextOrUntrustedUris() {
        assertNull(ClipboardFile.single(ClipData.newPlainText("text","content://test.documents/note.txt")));
        assertNull(ClipboardFile.single(ClipData.newHtmlText("text","page","<p>page</p>")));
        for(String u:new String[]{"https://test.invalid/a","file:///tmp/a","content://org.shiguang.share.inbox/a","content://x@test.documents/a"})
            assertNull(ClipboardFile.single(uri("image/png",u)));
        ClipData many=uri("application/pdf","content://test.documents/a");many.addItem(new ClipData.Item("second"));
        assertNull(ClipboardFile.single(many));
    }
}
