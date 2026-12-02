#define _POSIX_C_SOURCE 200809L
#include "vim_mode.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <process.h>
#include <wchar.h>

static int is_vim_flag(const wchar_t *arg) {
    return !wcscmp(arg, L"-v") || !wcscmp(arg, L"--vim");
}

int ze_vim_dispatch_windows(void) {
    int argc=0;wchar_t **argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(!argv)return -1;
    int requested=0,options=1;
    for(int i=1;i<argc;i++) {
        if(options&&!wcscmp(argv[i],L"--")){options=0;continue;}
        if(options&&is_vim_flag(argv[i]))requested=1;
    }
    if(!requested){LocalFree(argv);return -1;}
    if(!GetConsoleWindow()) {
        if(AttachConsole(ATTACH_PARENT_PROCESS)||AllocConsole()) {
            (void)freopen("CONIN$","r",stdin);
            (void)freopen("CONOUT$","w",stdout);
            (void)freopen("CONOUT$","w",stderr);
        }
    }
    const wchar_t **args=calloc((size_t)argc+2,sizeof(*args));
    if(!args){LocalFree(argv);fputs("zedit: out of memory.\n",stderr);return 1;}
    size_t n=2;args[0]=L"vim";args[1]=L"--";options=1;
    for(int i=1;i<argc;i++) {
        if(options&&!wcscmp(argv[i],L"--")){options=0;continue;}
        if(options&&is_vim_flag(argv[i]))continue;
        args[n++]=argv[i];
    }
    if(n==2){free(args);LocalFree(argv);fputs("Usage: zedit -v|--vim [--] archive.zip [archive.zip ...]\n",stderr);return 2;}
    intptr_t status=_wspawnvp(_P_WAIT,L"vim",args);
    int saved=errno;free(args);LocalFree(argv);
    if(status!=-1)return (int)status;
    fprintf(stderr,"zedit: cannot start vim: %s. Install Vim and put vim.exe on PATH.\n",strerror(saved));
    return saved==ENOENT?127:126;
}
#else
#include <unistd.h>

static int is_vim_flag(const char *arg) {
    return !strcmp(arg, "-v") || !strcmp(arg, "--vim");
}
int ze_vim_dispatch(int argc,char **argv) {
    int requested=0,options=1;
    for(int i=1;i<argc;i++) {
        if(options&&!strcmp(argv[i],"--")){options=0;continue;}
        if(options&&is_vim_flag(argv[i]))requested=1;
    }
    if(!requested)return -1;
    char **args=calloc((size_t)argc+2,sizeof(*args));
    if(!args){fputs("zedit: out of memory.\n",stderr);return 1;}
    size_t n=2;args[0]=(char *)"vim";args[1]=(char *)"--";options=1;
    for(int i=1;i<argc;i++) {
        if(options&&!strcmp(argv[i],"--")){options=0;continue;}
        if(options&&is_vim_flag(argv[i]))continue;
        args[n++]=argv[i];
    }
    if(n==2){free(args);fputs("Usage: zedit -v|--vim [--] archive.zip [archive.zip ...]\n",stderr);return 2;}
    execvp("vim",args);
    int saved=errno;free(args);
    fprintf(stderr,"zedit: cannot start vim: %s. Install Vim and put vim on PATH.\n",strerror(saved));
    return saved==ENOENT?127:126;
}
#endif
