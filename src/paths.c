#define _XOPEN_SOURCE 700
#include "paths.h"
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#endif

char *ze_join_path(const char *dir, const char *name) {
    size_t n = strlen(dir), m = strlen(name);
    if (m > SIZE_MAX - n - 2)
        return NULL;
    char *out = malloc(n + m + 2);
    if (!out)
        return NULL;
    memcpy(out, dir, n);
    if (n && dir[n - 1] != '/'
#ifdef _WIN32
        && dir[n - 1] != '\\'
#endif
    )
        out[n++] = '/';
    memcpy(out + n, name, m + 1);
    return out;
}

int ze_zip_name(const char *name) {
    size_t n = strlen(name);
    if (n < 4)
        return 0;
    const unsigned char *p = (const unsigned char *)name + n - 4;
    return p[0] == '.' && tolower(p[1]) == 'z' && tolower(p[2]) == 'i' && tolower(p[3]) == 'p';
}

#ifdef _WIN32
static wchar_t *wide_path(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *p = n ? malloc((size_t)n * sizeof(*p)) : NULL;
    if (p)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, p, n);
    return p;
}
char *ze_absolute_dir(const char *path) {
    wchar_t *w = wide_path(path), *full = NULL;
    DWORD n = w ? GetFullPathNameW(w, 0, NULL, NULL) : 0;
    char *s = NULL;
    if (n && (full = malloc((size_t)n * sizeof(*full)))) {
        DWORD got = GetFullPathNameW(w, n, full, NULL);
        int count =
            got && got < n ? WideCharToMultiByte(CP_UTF8, 0, full, -1, NULL, 0, NULL, NULL) : 0;
        if (count && (s = malloc((size_t)count)))
            WideCharToMultiByte(CP_UTF8, 0, full, -1, s, count, NULL, NULL);
    }
    free(full);
    free(w);
    return s;
}
enum ze_file_kind ze_path_kind(const char *path) {
    wchar_t *p = wide_path(path);
    DWORD attr = p ? GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    free(p);
    if (attr == INVALID_FILE_ATTRIBUTES)
        return ZE_OTHER;
    return attr & FILE_ATTRIBUTE_DIRECTORY ? ZE_DIR : ZE_FILE;
}
int ze_read_dir(const char *path, int follow, ze_dir_visit visit, void *ctx, char *error,
                size_t en) {
    char *pattern = ze_join_path(path, "*");
    wchar_t *wide = pattern ? wide_path(pattern) : NULL;
    free(pattern);
    WIN32_FIND_DATAW data;
    HANDLE h = wide ? FindFirstFileW(wide, &data) : INVALID_HANDLE_VALUE;
    free(wide);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND && ze_path_kind(path) == ZE_DIR)
            return 1;
        snprintf(error, en, "Cannot open directory.");
        return 0;
    }
    int ok = 1;
    do {
        char name[4 * MAX_PATH + 1];
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data.cFileName, -1, name,
                                 sizeof(name), NULL, NULL))
            continue;
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        if (!follow && (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        enum ze_file_kind kind =
            data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? ZE_DIR : ZE_FILE;
        if (!visit(name, kind, ctx)) {
            FindClose(h);
            return 0;
        }
    } while (FindNextFileW(h, &data));
    if (GetLastError() != ERROR_NO_MORE_FILES) {
        snprintf(error, en, "Cannot read directory.");
        ok = 0;
    }
    FindClose(h);
    return ok;
}
#else
char *ze_absolute_dir(const char *path) { return realpath(path, NULL); }
static enum ze_file_kind kind_of(mode_t mode) {
    return S_ISDIR(mode) ? ZE_DIR : S_ISREG(mode) ? ZE_FILE : ZE_OTHER;
}
enum ze_file_kind ze_path_kind(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? kind_of(st.st_mode) : ZE_OTHER;
}
int ze_read_dir(const char *path, int follow, ze_dir_visit visit, void *ctx, char *error,
                size_t en) {
    DIR *dir = opendir(path);
    if (!dir) {
        snprintf(error, en, "%s", strerror(errno));
        return 0;
    }
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno) {
                snprintf(error, en, "%s", strerror(errno));
                ok = 0;
            }
            break;
        }
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        struct stat st;
        if (fstatat(dirfd(dir), ent->d_name, &st, follow ? 0 : AT_SYMLINK_NOFOLLOW))
            continue;
        if (!visit(ent->d_name, kind_of(st.st_mode), ctx)) {
            ok = 0;
            break;
        }
    }
    closedir(dir);
    return ok;
}
#endif
