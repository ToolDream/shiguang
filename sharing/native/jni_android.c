#include <string.h>
#include <jni.h>
#include <unistd.h>
#include "sharing.h"
JNIEXPORT jboolean JNICALL Java_org_shiguang_share_InboxActivity_openNative(JNIEnv *e,jclass c,jstring path) {
    const char *root=(*e)->GetStringUTFChars(e,path,0);
    if (!root) return JNI_FALSE;
    int ok=SGMobileNative(root);
    (*e)->ReleaseStringUTFChars(e,path,root);
    return ok ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jstring JNICALL Java_org_shiguang_share_InboxActivity_state(JNIEnv *e,jclass c) {
    char *s=SGState();
    if (!s) return NULL;
    jstring r=(*e)->NewStringUTF(e,s); SGFree(s); return r;
}
JNIEXPORT jstring JNICALL Java_org_shiguang_share_InboxActivity_control(JNIEnv *e,jclass c,jstring payload) {
    if (!payload) return NULL;
    const char *raw=(*e)->GetStringUTFChars(e,payload,0);
    if (!raw) return NULL;
    char *s=SGControl(raw);
    (*e)->ReleaseStringUTFChars(e,payload,raw);
    if (!s) return NULL;
    jstring r=(*e)->NewStringUTF(e,s); SGFree(s); return r;
}
JNIEXPORT void JNICALL Java_org_shiguang_share_InboxActivity_suspendNetwork(JNIEnv *e,jclass c){SGSuspend();}
JNIEXPORT void JNICALL Java_org_shiguang_share_InboxActivity_resumeNetwork(JNIEnv *e,jclass c){SGResume();}
JNIEXPORT void JNICALL Java_org_shiguang_share_InboxActivity_closePanel(JNIEnv *e,jclass c){SGClose();}
JNIEXPORT jboolean JNICALL Java_org_shiguang_share_InboxActivity_enabled(JNIEnv *e,jclass c){return SGActive()?JNI_TRUE:JNI_FALSE;}
extern void SGAndroidNetworks(char *);
JNIEXPORT void JNICALL Java_org_shiguang_share_InboxActivity_networks(JNIEnv *e,jclass c,jstring text) {
    const char *s=(*e)->GetStringUTFChars(e,text,0);
    if(s){SGAndroidNetworks((char *)s);(*e)->ReleaseStringUTFChars(e,text,s);}
}

JNIEXPORT jstring JNICALL Java_org_shiguang_share_InboxActivity_capture(JNIEnv *e,jclass c){
    char *s=SGMobileCapture(); if(!s)return NULL;
    jstring r=(*e)->NewStringUTF(e,s);SGFree(s);return r;
}
JNIEXPORT jstring JNICALL Java_org_shiguang_share_InboxActivity_choose(JNIEnv *e,jclass c,jstring frozen,jstring selection){
    const char *f=(*e)->GetStringUTFChars(e,frozen,0);
    if(!f)return NULL;
    const char *v=(*e)->GetStringUTFChars(e,selection,0);
    char *s=v?SGMobileChoose(f,v):NULL;
    if(v)(*e)->ReleaseStringUTFChars(e,selection,v);
    (*e)->ReleaseStringUTFChars(e,frozen,f);
    if(!s)return NULL;
    jstring r=(*e)->NewStringUTF(e,s); SGFree(s); return r;
}
// name uses standard UTF-8 (not JNI modified UTF-8, which corrupts emoji).
JNIEXPORT jstring JNICALL Java_org_shiguang_share_InboxActivity_submit(JNIEnv *e,jclass c,jstring ceiling,jbyteArray utf8,jint fd){
    const char *s=(*e)->GetStringUTFChars(e,ceiling,0);
    if(!s){close(fd);return NULL;}
    char name[201]={0};jsize len=(*e)->GetArrayLength(e,utf8);
    jstring r=NULL;
    if(len<1||len>200){r=(*e)->NewStringUTF(e,"文件名不支持");}
    else {(*e)->GetByteArrayRegion(e,utf8,0,len,(jbyte*)name);
        if(memchr(name,0,len))r=(*e)->NewStringUTF(e,"文件名不支持");
        else {char *err=SGMobileSubmitFD(s,name,fd);fd=-1;if(err){r=(*e)->NewStringUTF(e,err);SGFree(err);}}
    }
    if(fd>=0)close(fd);
    (*e)->ReleaseStringUTFChars(e,ceiling,s);return r;
}
