#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <richedit.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "zip.h"
#include "vim_mode.h"
#include "terminal.h"
#include "cli.h"
enum {ID_OPEN=101,ID_SAVE,ID_SAVE_AS,ID_LIST,ID_EDIT};
static HWND window,list,editor,status,open_button,save_button,save_as_button;
static HFONT ui_font,text_font;
static ze_archive *archive;
static int active=-1,loading,buffer_dirty,scale=100;
static wchar_t *wide(const char *s) {
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s,-1,NULL,0);
    wchar_t *p=n?malloc((size_t)n*sizeof(*p)):NULL;
    if(p)MultiByteToWideChar(CP_UTF8,0,s,-1,p,n);
    return p;
}
static char *utf8(const wchar_t *s) {
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s,-1,NULL,0,NULL,NULL);
    char *p=n?malloc((size_t)n):NULL;
    if(p)WideCharToMultiByte(CP_UTF8,0,s,-1,p,n,NULL,NULL);
    return p;
}
static void report(const char *s) {wchar_t *w=wide(s);MessageBoxW(window,w?w:L"Out of memory.",L"zedit",MB_OK|MB_ICONERROR);free(w);}
static void status_text(const char *s) {wchar_t *w=wide(s);if(w){SetWindowTextW(status,w);free(w);}}
static void title(void) {
    const char *name=archive?archive->path:"ZIP text editor";size_t n=strlen(name)+32;
    char *s=malloc(n);if(!s)return;
    snprintf(s,n,"%s%s — zedit",buffer_dirty||ze_dirty(archive)?"* ":"",name);
    wchar_t *w=wide(s);if(w){SetWindowTextW(window,w);free(w);}free(s);
    EnableWindow(save_button,archive!=NULL);EnableWindow(save_as_button,archive!=NULL);
}
static void draw_entry(const DRAWITEMSTRUCT *item) {
    int selected = (item->itemState & ODS_SELECTED) != 0;
    int background = selected ? COLOR_HIGHLIGHT : COLOR_WINDOW;
    HDC dc = item->hDC;
    RECT rect = item->rcItem;
    FillRect(dc, &rect, GetSysColorBrush(background));
    if (archive && item->itemID < archive->count) {
        const ze_entry *entry = &archive->entries[item->itemID];
        wchar_t *name = wide(entry->name);
        SetTextColor(dc, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
        SetBkMode(dc, TRANSPARENT);
        rect.left += 3;
        UINT format = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
        if (entry->dirty) {
            SIZE mark;
            DrawTextW(dc, L"* ", 2, &rect, format);
            if (GetTextExtentPoint32W(dc, L"* ", 2, &mark)) rect.left += mark.cx;
        }
        if (name) { DrawTextW(dc, name, -1, &rect, format); free(name); }
    }
    if (item->itemState & ODS_FOCUS) DrawFocusRect(dc, &item->rcItem);
}
static LRESULT list_character(wchar_t key, int current) {
    if (!archive || !archive->count || key < L' ') return -1;
    size_t row = current < 0 ? archive->count - 1 : (size_t)current;
    for (size_t i = 0; i < archive->count; i++) {
        if (++row == archive->count) row = 0;
        const char *name = archive->entries[row].name;
        if (!*name) continue;
        wchar_t first[2];
        size_t bytes = 1;
        while ((name[bytes] & 0xc0) == 0x80) bytes++;
        if (MultiByteToWideChar(CP_UTF8, 0, name, (int)bytes, first, 2) > 0 &&
            CompareStringOrdinal(first, 1, &key, 1, TRUE) == CSTR_EQUAL) return (LRESULT)row;
    }
    return -2;
}
static int commit(void) {
    if(!archive||active<0||!buffer_dirty)return 1;
    int n=GetWindowTextLengthW(editor);wchar_t *w=malloc(((size_t)n+1)*sizeof(*w));
    if(!w){report("Out of memory.");return 0;}
    GetWindowTextW(editor,w,n+1);char *s=utf8(w);free(w);
    if(!s){report("Cannot convert editor text to UTF-8.");return 0;}
    char error[256];int ok=ze_set_text(archive,(size_t)active,s,error,sizeof(error));free(s);
    if(!ok){report(error);return 0;}
    buffer_dirty=0;InvalidateRect(list,NULL,FALSE);title();return 1;
}
static wchar_t *editor_text(const char *text) {
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!units) return NULL;
    size_t lines = 0;
    for (const char *p = text; (p = strchr(p, '\n')) != NULL; p++) lines++;
    wchar_t *out = malloc(((size_t)units + lines) * sizeof(*out));
    if (!out) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, out, units)) { free(out); return NULL; }
    /* Make room for RichEdit's CRs in the same UTF-16 allocation. */
    size_t from = (size_t)units, to = from + lines;
    while (to != from) {
        wchar_t c = out[--from];
        out[--to] = c;
        if (c == L'\n') out[--to] = L'\r';
    }
    return out;
}
static void selected(int index) {
    if(loading)return;
    if(!commit()){SendMessageW(list,LB_SETCURSEL,(WPARAM)active,0);return;}
    loading=1;active=-1;char error[256],*text=NULL;
    if(archive&&index>=0)text=ze_text(archive,(size_t)index,error,sizeof(error));
    if(text) {
        wchar_t *w=editor_text(text);
        free(text);
        if(w){SetWindowTextW(editor,w);free(w);active=index;}
        if(active<0)status_text("Out of memory.");
        else {
            ze_entry *f=&archive->entries[index];size_t cap=strlen(f->name)+64;char *s=malloc(cap);
            if(s){snprintf(s,cap,"%s  |  UTF-8%s  |  %s",f->name,f->bom?" BOM":"",f->newline==1?"CRLF":f->newline==2?"CR":"LF");status_text(s);free(s);}
        }
    } else {
        SetWindowTextW(editor,L"");status_text(index>=0?error:"Open a ZIP and choose a text file.");
    }
    SendMessageW(editor,EM_SETREADONLY,active<0,0);SendMessageW(editor,EM_EMPTYUNDOBUFFER,0,0);
    buffer_dirty=0;loading=0;title();
}
static char *choose(int save) {
    wchar_t *path=calloc(32768,sizeof(*path));if(!path)return NULL;
    if(save&&archive){wchar_t *w=wide(archive->path);if(w){wcsncpy(path,w,32767);free(w);}}
    OPENFILENAMEW ofn={0};ofn.lStructSize=sizeof(ofn);ofn.hwndOwner=window;ofn.lpstrFile=path;ofn.nMaxFile=32768;
    ofn.lpstrFilter=L"ZIP archives (*.zip)\0*.zip\0All files\0*.*\0";ofn.lpstrDefExt=L"zip";
    ofn.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|(save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);
    BOOL ok=save?GetSaveFileNameW(&ofn):GetOpenFileNameW(&ofn);
    char *result=ok?utf8(path):NULL;free(path);return result;
}
static int save_zip(int as) {
    if(!archive||!commit())return 0;
    char *path=as?choose(1):NULL;
    if(!as){path=malloc(strlen(archive->path)+1);if(path)strcpy(path,archive->path);}
    if(!path)return 0;
    char error[256];int ok=ze_save(archive,path,error,sizeof(error));free(path);
    if(!ok){report(error);return 0;}
    buffer_dirty=0;InvalidateRect(list,NULL,FALSE);title();return 1;
}
static int can_leave(void) {
    if(!buffer_dirty&&!ze_dirty(archive))return 1;
    int answer=MessageBoxW(window,L"Save changes to the ZIP?",L"zedit",MB_YESNOCANCEL|MB_ICONQUESTION);
    return answer==IDNO||(answer==IDYES&&save_zip(0));
}
static void open_path(const char *path) {
    if(!can_leave())return;
    char error[256];ze_archive *next=ze_open(path,error,sizeof(error));if(!next){report(error);return;}
    ze_close(archive);archive=next;active=-1;buffer_dirty=0;loading=1;SetWindowTextW(editor,L"");loading=0;
    SendMessageW(list,LB_SETCOUNT,(WPARAM)archive->count,0);
    SendMessageW(list,LB_SETCURSEL,(WPARAM)-1,0);InvalidateRect(list,NULL,TRUE);
    title();status_text("Choose an entry. UTF-8 text, up to 32 MiB per entry.");
    for(size_t i=0;i<archive->count;i++)if(!archive->entries[i].directory) {
        SendMessageW(list,LB_SETCURSEL,(WPARAM)i,0);selected((int)i);break;
    }
}
static int px(int n){return n*scale/100;}
static void layout(void) {
    RECT r;GetClientRect(window,&r);int w=r.right,h=r.bottom,left=px(140),bar=px(48),bottom=px(28);
    if(left>w/2)left=w/2;
    MoveWindow(open_button,px(10),px(9),px(100),px(30),TRUE);
    MoveWindow(save_button,px(120),px(9),px(80),px(30),TRUE);
    MoveWindow(save_as_button,px(210),px(9),px(100),px(30),TRUE);
    MoveWindow(list,0,bar,left,h-bar-bottom>0?h-bar-bottom:0,TRUE);
    MoveWindow(editor,left+px(1),bar,w-left-px(1)>0?w-left-px(1):0,h-bar-bottom>0?h-bar-bottom:0,TRUE);
    MoveWindow(status,px(8),h-bottom,w-px(16)>0?w-px(16):0,bottom,TRUE);
}
static HWND control(const wchar_t *cls,const wchar_t *text,DWORD style,int id) {
    HWND h=CreateWindowExW(0,cls,text,WS_CHILD|WS_VISIBLE|style,0,0,0,0,window,(HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
    SendMessageW(h,WM_SETFONT,(WPARAM)ui_font,TRUE);return h;
}
static LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE: {
        window=hwnd;HDC dc=GetDC(hwnd);int dpi=GetDeviceCaps(dc,LOGPIXELSY);ReleaseDC(hwnd,dc);scale=dpi*100/96;
        ui_font=CreateFontW(-MulDiv(10,dpi,72),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        text_font=CreateFontW(-MulDiv(11,dpi,72),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,FIXED_PITCH,L"Consolas");
        open_button=control(L"BUTTON",L"Open ZIP",WS_TABSTOP|BS_PUSHBUTTON,ID_OPEN);
        save_button=control(L"BUTTON",L"Save",WS_TABSTOP|BS_PUSHBUTTON,ID_SAVE);
        save_as_button=control(L"BUTTON",L"Save As…",WS_TABSTOP|BS_PUSHBUTTON,ID_SAVE_AS);
        list=control(L"LISTBOX",L"",LBS_NOTIFY|LBS_OWNERDRAWFIXED|LBS_NODATA|LBS_WANTKEYBOARDINPUT|LBS_NOINTEGRALHEIGHT|WS_VSCROLL|WS_HSCROLL|WS_BORDER|WS_TABSTOP,ID_LIST);
        SendMessageW(list,LB_SETHORIZONTALEXTENT,px(2000),0);
        editor=control(MSFTEDIT_CLASS,L"",ES_MULTILINE|ES_WANTRETURN|ES_NOHIDESEL|WS_VSCROLL|WS_HSCROLL|ES_AUTOHSCROLL|ES_AUTOVSCROLL|WS_TABSTOP,ID_EDIT);
        if(!editor)return -1;
        SendMessageW(editor,EM_SETTEXTMODE,TM_PLAINTEXT|TM_MULTILEVELUNDO,0);
        SendMessageW(editor,EM_SETUNDOLIMIT,128,0);SendMessageW(editor,EM_EXLIMITTEXT,0,ZE_TEXT_LIMIT);
        SendMessageW(editor,EM_SETEVENTMASK,0,ENM_CHANGE);SendMessageW(editor,WM_SETFONT,(WPARAM)text_font,TRUE);
        SendMessageW(editor,EM_SETREADONLY,TRUE,0);
        status=control(L"STATIC",L"Open a ZIP and choose a text file.",SS_LEFT|SS_CENTERIMAGE,0);
        DragAcceptFiles(hwnd,TRUE);title();return 0;
    }
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *item=(MEASUREITEMSTRUCT *)lp;
        if(item->CtlID==ID_LIST){item->itemHeight=(UINT)px(21);return TRUE;}
        break;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *item=(const DRAWITEMSTRUCT *)lp;
        if(item->CtlID==ID_LIST){draw_entry(item);return TRUE;}
        break;
    }
    case WM_CHARTOITEM:
        if((HWND)lp==list)return list_character((wchar_t)LOWORD(wp),(int)SendMessageW(list,LB_GETCURSEL,0,0));
        break;
    case WM_VKEYTOITEM:return -1;
    case WM_SIZE:layout();return 0;
    case WM_COMMAND:
        switch(LOWORD(wp)) {
        case ID_OPEN: {char *p=choose(0);if(p){open_path(p);free(p);}return 0;}
        case ID_SAVE:save_zip(0);return 0;
        case ID_SAVE_AS:save_zip(1);return 0;
        case ID_LIST:if(HIWORD(wp)==LBN_SELCHANGE)selected((int)SendMessageW(list,LB_GETCURSEL,0,0));return 0;
        case ID_EDIT:if(HIWORD(wp)==EN_CHANGE&&!loading&&active>=0&&!buffer_dirty){buffer_dirty=1;title();}return 0;
        }break;
    case WM_DROPFILES: {
        HDROP drop=(HDROP)wp;UINT n=DragQueryFileW(drop,0,NULL,0);wchar_t *w=malloc(((size_t)n+1)*sizeof(*w));
        if(w){DragQueryFileW(drop,0,w,n+1);char *p=utf8(w);if(p){open_path(p);free(p);}free(w);}DragFinish(drop);return 0;
    }
    case WM_CLOSE:if(can_leave())DestroyWindow(hwnd);return 0;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,PWSTR command,int show) {
    (void)previous;(void)command;
    int help_status=ze_help_dispatch_windows();if(help_status>=0)return help_status;
    int terminal_status=ze_terminal_dispatch_windows();if(terminal_status>=0)return terminal_status;
    int vim_status=ze_vim_dispatch_windows();if(vim_status>=0)return vim_status;
    SetProcessDPIAware();
    HMODULE rich=LoadLibraryW(L"Msftedit.dll");
    if(!rich){MessageBoxW(NULL,L"Cannot load Windows RichEdit.",L"zedit",MB_OK|MB_ICONERROR);return 1;}
    WNDCLASSW wc={0};wc.lpfnWndProc=proc;wc.hInstance=instance;wc.lpszClassName=L"zedit";
    wc.hCursor=LoadCursorW(NULL,IDC_ARROW);wc.hIcon=LoadIconW(NULL,IDI_APPLICATION);wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1);
    RegisterClassW(&wc);
    HWND hwnd=CreateWindowExW(0,L"zedit",L"zedit",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,1100,760,NULL,NULL,instance,NULL);
    if(!hwnd){FreeLibrary(rich);return 1;}
    ShowWindow(hwnd,show);UpdateWindow(hwnd);
    int argc;wchar_t **argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(argv&&argc>1){char *p=utf8(argv[1]);if(p){open_path(p);free(p);}}if(argv)LocalFree(argv);
    ACCEL shortcuts[]={{FVIRTKEY|FCONTROL,'O',ID_OPEN},{FVIRTKEY|FCONTROL,'S',ID_SAVE},{FVIRTKEY|FCONTROL|FSHIFT,'S',ID_SAVE_AS}};
    HACCEL acc=CreateAcceleratorTableW(shortcuts,3);MSG msg;
    while(GetMessageW(&msg,NULL,0,0)>0)if(!TranslateAcceleratorW(hwnd,acc,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}
    DestroyAcceleratorTable(acc);ze_close(archive);DeleteObject(ui_font);DeleteObject(text_font);FreeLibrary(rich);return 0;
}
