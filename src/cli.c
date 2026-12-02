#include "cli.h"
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <wchar.h>
#else
#include <string.h>
#endif

static int print_help(void) {
#ifdef _WIN32
    /* Keep any redirected stdout supplied to the GUI executable. */
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED)
            return 1;
        if (!freopen("CONOUT$", "w", stdout))
            return 1;
    }
#endif
    static const char help[] =
        "Usage: zedit [archive.zip]\n"
        "       zedit -t|--terminal [--] [archive.zip]\n"
        "       zedit -v|--vim [--] archive.zip [archive.zip ...]\n"
        "       zedit -h|--help\n"
        "\n"
        "With no mode option, open the graphical editor.\n"
        "\n"
        "  -t, --terminal      Run the terminal editor. Press F1 for shortcuts.\n"
        "  -v, --vim           Open one or more ZIPs with Vim's ZIP plugin.\n"
        "  -h, --help          Show this help and exit.\n"
#if !defined(_WIN32) && !defined(__APPLE__)
        "  --native-text-view  Use the standard GTK text view in the GUI.\n"
#endif
        ;
    return fputs(help, stdout) == EOF || fflush(stdout) == EOF;
}

#ifdef _WIN32
int ze_help_dispatch_windows(void) {
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return -1;
    int status = -1;
    for (int i = 1; i < argc && wcscmp(argv[i], L"--"); i++) {
        if (!wcscmp(argv[i], L"-h") || !wcscmp(argv[i], L"--help")) {
            status = print_help();
            break;
        }
    }
    LocalFree(argv);
    return status;
}
#else
int ze_help_dispatch(int argc, char *const argv[]) {
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++)
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
            return print_help();
    return -1;
}
#endif
