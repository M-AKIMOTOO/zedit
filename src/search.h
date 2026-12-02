#ifndef ZEDIT_SEARCH_H
#define ZEDIT_SEARCH_H
#include "zip.h"

typedef int (*ze_cancel_fn)(void *);
typedef void (*ze_hit_fn)(void *, const char *, size_t);
typedef struct {
    size_t matches, files, skipped;
} SearchCounts;
typedef struct {
    const char *query, *value;
    size_t query_len;
    SearchCounts counts;
    int preview, changed;
    ze_cancel_fn cancel;
    void *cancel_data;
    ze_hit_fn hit;
    void *hit_data;
} EntrySearch;

size_t ze_match_count(const char *text, const char *query, size_t query_len);
char *ze_replace_literal(const char *text, const char *query, const char *value, size_t count);
int ze_scan_entry(ze_archive *, size_t, ze_replacement *, void *, char *, size_t);

typedef struct {
    size_t index;
    ze_replacement change;
} StagedEdit;
typedef struct {
    StagedEdit *edits;
    size_t count;
    char *active_text;
    SearchCounts counts;
} ze_edit_plan;
int ze_plan_archive(ze_archive *zip, const char *query, const char *value, int active,
                    ze_edit_plan *plan, char *error, size_t en);
void ze_plan_clear(ze_edit_plan *plan);

typedef struct {
    char *path;
    ze_version version;
    uint32_t directory_crc;
    int saved;
} ZipMatch;
typedef struct {
    const char *folder, *query, *value;
    ZipMatch *matches;
    size_t match_count, match_capacity;
    char *results;
    size_t result_len;
    SearchCounts counts;
    size_t archives, failed, saved;
    int invalid_plan, result_truncated;
    ze_cancel_fn cancel;
    void *cancel_data;
} ze_folder_job;
void ze_preview_folder(ze_folder_job *job);
void ze_apply_folder(ze_folder_job *job);
ZipMatch *ze_folder_open_match(ze_folder_job *job, const ze_archive *archive);
void ze_folder_clear(ze_folder_job *job);
#endif
