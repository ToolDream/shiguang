// CI-only interactive probe of the actual extracted executable. No clipboard,
// URLs, device keys, default-browser overrides or synthetic app entry points.
#define UNICODE
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static DWORD target;
static HWND controller, popup;
static BOOL page;
typedef struct {
    BOOL heading, devices;
} TransferControls;

static BOOL CALLBACK transfer_controls(HWND w, LPARAM context) {
    TransferControls *controls = (TransferControls *)context;
    DWORD pid = 0;
    WCHAR kind[32];
    GetWindowThreadProcessId(w, &pid);
    if (pid != target || !IsWindowVisible(w) || !GetClassNameW(w, kind, ARRAYSIZE(kind)))
        return TRUE;
    BOOL heading = !_wcsicmp(kind, L"Static");
    BOOL button = !_wcsicmp(kind, L"Button");
    if (!heading && !button) return TRUE;

    WCHAR label[128];
    DWORD_PTR length = 0;
    // GetWindowText cannot read another process's child controls.
    if (SendMessageTimeoutW(w, WM_GETTEXT, ARRAYSIZE(label), (LPARAM)label, SMTO_ABORTIFHUNG, 250, &length)
        && length) {
        if (heading && !wcscmp(label, L"传输记录")) controls->heading = TRUE;
        if (button && !wcscmp(label, L"我的设备")) controls->devices = TRUE;
    }
    return !(controls->heading && controls->devices);
}
static BOOL CALLBACK find_windows(HWND w, LPARAM unused) {
    (void)unused;
    DWORD pid=0;GetWindowThreadProcessId(w,&pid);
    WCHAR text[256];
    if (pid==target && GetClassNameW(w,text,256)) {
        if (!wcscmp(text,L"Shiguang.Controller")) controller=w;
        if (!wcscmp(text,L"#32768") && IsWindowVisible(w)) popup=w;
        if (IsWindowVisible(w) && !IsIconic(w) && GetWindowTextW(w,text,256) && !wcscmp(text,L"拾光截图")) {
            TransferControls controls = {0};
            EnumChildWindows(w, transfer_controls, (LPARAM)&controls);
            if (controls.heading && controls.devices) page = TRUE;
        }
    }
    return TRUE;
}
int main(int argc,char **argv){
    if(argc!=2 || !getenv("GITHUB_ACTIONS") || !getenv("RUNNER_ENVIRONMENT") ||
       strcmp(getenv("RUNNER_ENVIRONMENT"),"github-hosted"))return 2;
    target=(DWORD)strtoul(argv[1],NULL,10);
    EnumWindows(find_windows,0);
    if(!target || !controller || page)return 3;
    // Same notification Explorer sends on tray context-menu activation. Select
    // the real popup item, rather than posting CMD_SHARE around the menu logic.
    if(!PostMessageW(controller,WM_APP+1,0,WM_CONTEXTMENU))return 4;
    for(int i=0;i<50&&!popup;i++){Sleep(100);EnumWindows(find_windows,0);}
    DWORD_PTR result=0;
    if (!popup || !SendMessageTimeoutW(popup,0x01e1 /* MN_GETHMENU */,0,0,SMTO_ABORTIFHUNG,1500,&result))return 5;
    HMENU menu=(HMENU)result;BOOL selected=FALSE;
    for(int i=0;i<GetMenuItemCount(menu);i++){
        WCHAR label[100];RECT r;
        if(!GetMenuStringW(menu,i,label,100,MF_BYPOSITION)||!wcsstr(label,L"传输")||
           !GetMenuItemRect(NULL,menu,i,&r))continue;
        POINT p={(r.left+r.right)/2,(r.top+r.bottom)/2};
        if (WindowFromPoint(p)!=popup || !SetCursorPos(p.x,p.y))return 6;
        INPUT clicks[2]={0};clicks[0].type=clicks[1].type=INPUT_MOUSE;
        clicks[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;clicks[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
        selected=SendInput(2,clicks,sizeof(INPUT))==2;break;
    }
    if(!selected)return 7;
    for(int i=0;i<150&&!page;i++){Sleep(200);EnumWindows(find_windows,0);}
    if(!page)return 8;
    puts("Extracted app: tray menu opened the app-owned Transfer page");return 0;
}
