#define wWinMain zedit_gui_main
#include "../src/win32.c"
#undef wWinMain
static int result;
static int check(int condition,const char *message) {
    if(condition)return 1;
    fprintf(stderr,"Win32 smoke: %s\n",message);result=1;return 0;
}
static void CALLBACK discard(HWND hwnd,UINT message,UINT_PTR timer,DWORD time) {
    (void)hwnd;(void)message;(void)time;
    HWND dialog=FindWindowW(L"#32770",L"zedit");
    if(dialog){KillTimer(NULL,timer);PostMessageW(dialog,WM_COMMAND,IDNO,0);}
}
static void CALLBACK exercise(HWND hwnd,UINT message,UINT_PTR timer,DWORD time) {
    (void)hwnd;(void)message;(void)time;KillTimer(NULL,timer);
    if(!check(archive&&active==0,"initial text selection"))goto done;
    wchar_t text[256];GetWindowTextW(editor,text,256);
    if(!check(!wcscmp(text,L"one\r\ntwo\r\n"),"initial editor contents"))goto done;
    SendMessageW(editor,EM_SETSEL,(WPARAM)-1,(LPARAM)-1);
    SendMessageW(editor,EM_REPLACESEL,TRUE,(LPARAM)L"追加\r\n");
    if(!check(buffer_dirty,"editing marks buffer dirty"))goto done;
    SendMessageW(list,LB_SETCURSEL,1,0);selected(1);
    if(!check(active==1&&archive->entries[0].dirty,"switching entries commits the old buffer"))goto done;
    if(!check(save_zip(0)&&!ze_dirty(archive),"saving clears modified state"))goto done;
    SendMessageW(list,LB_SETCURSEL,0,0);selected(0);GetWindowTextW(editor,text,256);
    if(!check(!wcscmp(text,L"one\r\ntwo\r\n追加\r\n"),"edited text survives save and selection"))goto done;
    SendMessageW(editor,EM_SETSEL,(WPARAM)-1,(LPARAM)-1);
    SendMessageW(editor,EM_REPLACESEL,TRUE,(LPARAM)L"undo me");
    SendMessageW(editor,EM_UNDO,0,0);GetWindowTextW(editor,text,256);
    if(!check(!wcscmp(text,L"one\r\ntwo\r\n追加\r\n"),"undo"))goto done;
    if(!check(commit()&&!ze_dirty(archive),"undoing to saved text clears modification"))goto done;
    SendMessageW(editor,EM_SETSEL,(WPARAM)-1,(LPARAM)-1);
    SendMessageW(editor,EM_REPLACESEL,TRUE,(LPARAM)L"discard me");
    SetTimer(NULL,0,100,discard);
    if(!check(can_leave()&&buffer_dirty&&!ze_dirty(archive),"discard works without requiring a buffer commit"))goto done;
done:
    DestroyWindow(window);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE previous,PWSTR command,int show) {
    SetTimer(NULL,0,200,exercise);
    int rc=zedit_gui_main(instance,previous,command,show);return result?result:rc;
}
