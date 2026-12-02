#ifndef ZEDIT_PATHS_H
#define ZEDIT_PATHS_H
#include <stddef.h>

enum ze_file_kind { ZE_OTHER, ZE_FILE, ZE_DIR };
typedef int (*ze_dir_visit)(const char *name, enum ze_file_kind kind, void *context);
int ze_read_dir(const char *path, int follow_links, ze_dir_visit visit, void *context, char *error,
                size_t en);
enum ze_file_kind ze_path_kind(const char *path);
int ze_zip_name(const char *name);
char *ze_absolute_dir(const char *path);
char *ze_join_path(const char *dir, const char *name);
#endif
