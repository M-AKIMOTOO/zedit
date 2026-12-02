#ifndef ZEDIT_ZIP_H
#define ZEDIT_ZIP_H
#include <stddef.h>
#include <stdint.h>
#define ZE_TEXT_LIMIT (32u * 1024u * 1024u)

typedef struct {
    char *name;
    unsigned char *raw_name, *replacement;
    uint64_t size, compressed_size, local, central;
    size_t replacement_size;
    uint32_t crc, central_size;
    uint16_t name_size, method, flags;
    unsigned char directory, dirty, bom, newline, loaded, wide_sizes;
} ze_entry;

typedef struct {
    uint64_t device, inode, size, modified, changed;
} ze_version;
typedef struct ze_source ze_source;
typedef struct {
    char *path;
    ze_source *source;
    ze_version version;
    ze_entry *entries;
    size_t count, dirty_count;
    uint64_t central, central_size, prefix, eocd, zip64_end;
    uint32_t directory_crc;
} ze_archive;

ze_archive *ze_open(const char *utf8_path, char *error, size_t error_size);
void ze_close(ze_archive *archive);
int ze_same_version(const ze_version *a, const ze_version *b);
/* Returned UTF-8 text uses LF and belongs to the caller. */
char *ze_text(ze_archive *archive, size_t index, char *error, size_t error_size);
typedef struct { unsigned char *data; size_t size; } ze_replacement;
/* prepare compares against the on-disk member. install takes ownership of the result. */
int ze_prepare_text(ze_archive *archive, size_t index, const char *utf8, ze_replacement *result,
                    char *error, size_t error_size);
void ze_install_text(ze_archive *archive, size_t index, ze_replacement result);
int ze_set_text(ze_archive *archive, size_t index, const char *utf8, char *error, size_t error_size);
int ze_save(ze_archive *archive, const char *utf8_path, char *error, size_t error_size);
/* A folder rewrite prepares one member at a time. A null result copies the original member. */
typedef int (*ze_transform)(ze_archive *, size_t, ze_replacement *, void *, char *, size_t);
int ze_rewrite(ze_archive *archive, ze_transform transform, void *context, char *error, size_t error_size);
int ze_dirty(const ze_archive *archive);
int ze_utf8(const unsigned char *text, size_t size);
#endif
