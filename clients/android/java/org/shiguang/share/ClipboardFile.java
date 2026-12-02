package org.shiguang.share;
import android.content.ClipData;
import android.net.Uri;

final class ClipboardFile {
    static boolean allowed(Uri u) {
        return u!=null && "content".equals(u.getScheme()) && u.getAuthority()!=null && !u.getAuthority().isEmpty()
            && u.getUserInfo()==null && !InboxProvider.AUTH.equalsIgnoreCase(u.getAuthority());
    }
    static Uri single(ClipData data) {
        if(data==null||data.getItemCount()!=1)return null;
        // MIME describes the document too: a text/plain item may be a granted .txt URI.
        Uri u=data.getItemAt(0).getUri();return allowed(u)?u:null;
    }
}
