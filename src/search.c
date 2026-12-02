#include "search.h"
#include "paths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t ze_match_count(const char *text, const char *query, size_t qn) {
    size_t count = 0;
    if (qn)
        for (const char *p = text; (p = strstr(p, query)) != NULL; p += qn)
            count++;
    return count;
}
static int replacement_size(size_t n, size_t qn, size_t vn, size_t count, size_t *size) {
    size_t unchanged = n - count * qn;
    if (unchanged > ZE_TEXT_LIMIT || (vn && count > (ZE_TEXT_LIMIT - unchanged) / vn))
        return 0;
    *size = unchanged + count * vn;
    return 1;
}
char *ze_replace_literal(const char *text, const char *query, const char *value, size_t count) {
    size_t qn = strlen(query), vn = strlen(value), size;
    if (!qn || !replacement_size(strlen(text), qn, vn, count, &size))
        return NULL;
    char *out = malloc(size + 1);
    if (!out)
        return NULL;
    char *next = out;
    const char *p = text, *match;
    while ((match = strstr(p, query)) != NULL) {
        size_t n = (size_t)(match - p);
        memcpy(next, p, n);
        next += n;
        memcpy(next, value, vn);
        next += vn;
        p = match + qn;
    }
    strcpy(next, p);
    return out;
}
int ze_scan_entry(ze_archive *zip, size_t i, ze_replacement *change, void *context, char *error,
                  size_t en) {
    EntrySearch *s = context;
    if (s->cancel && s->cancel(s->cancel_data))
        return 0;
    ze_entry *entry = &zip->entries[i];
    if (entry->directory)
        return 1;
    char *text = ze_text(zip, i, NULL, 0);
    if (!text) {
        s->counts.skipped++;
        return 1;
    }
    size_t count = ze_match_count(text, s->query, s->query_len);
    int ok = 1;
    if (count) {
        s->counts.matches += count;
        s->counts.files++;
        if (s->hit)
            s->hit(s->hit_data, entry->name, count);
        if (s->value && strcmp(s->query, s->value)) {
            size_t limit = ZE_TEXT_LIMIT - (entry->bom ? 3u : 0u), size;
            if (entry->newline == 1)
                limit /= 2;
            if (s->preview && !strchr(s->value, '\r') &&
                replacement_size(strlen(text), s->query_len, strlen(s->value), count, &size) &&
                size <= limit) {
                s->changed = 1;
            } else {
                char *out = ze_replace_literal(text, s->query, s->value, count);
                free(text);
                if (!out) {
                    snprintf(error, en, "%s: replacement exceeds 32 MiB or memory is full",
                             entry->name);
                    return 0;
                }
                ok = ze_prepare_text(zip, i, out, change, error, en);
                free(out);
                if (change->data)
                    s->changed = 1;
                return ok;
            }
        }
    }
    free(text);
    return ok;
}

void ze_plan_clear(ze_edit_plan *p) {
    for (size_t i = 0; i < p->count; i++)
        free(p->edits[i].change.data);
    free(p->active_text);
    free(p->edits);
    *p = (ze_edit_plan){0};
}
int ze_plan_archive(ze_archive *zip, const char *query, const char *value, int active,
                    ze_edit_plan *p, char *error, size_t en) {
    EntrySearch s = {.query = query, .value = value, .query_len = strlen(query)};
    size_t cap = 0;
    for (size_t i = 0; i < zip->count; i++) {
        StagedEdit edit = {.index = i};
        size_t before = s.counts.files;
        if (!ze_scan_entry(zip, i, &edit.change, &s, error, en))
            goto failed;
        if (before == s.counts.files || !strcmp(query, value))
            continue;
        if (p->count == cap) {
            cap = cap ? cap * 2 : 8;
            StagedEdit *more =
                cap <= SIZE_MAX / sizeof(*more) ? realloc(p->edits, cap * sizeof(*more)) : NULL;
            if (!more) {
                free(edit.change.data);
                snprintf(error, en, "Out of memory.");
                goto failed;
            }
            p->edits = more;
        }
        p->edits[p->count++] = edit;
        if (active >= 0 && i == (size_t)active) {
            ze_archive staging = *zip;
            ze_entry entry = zip->entries[i];
            entry.replacement = edit.change.data;
            entry.replacement_size = edit.change.size;
            entry.dirty = entry.replacement != NULL;
            staging.entries = &entry;
            staging.count = 1;
            p->active_text = ze_text(&staging, 0, error, en);
            if (!p->active_text)
                goto failed;
        }
    }
    p->counts = s.counts;
    return 1;
failed:
    ze_plan_clear(p);
    return 0;
}

#define REPORT_LIMIT (128u * 1024u)
static void append(ze_folder_job *j, const char *s, int clean) {
    static const char shortened[] = "\nResult list shortened.\n";
    if (j->result_truncated)
        return;
    if (!j->results) {
        j->results = malloc(REPORT_LIMIT + sizeof(shortened));
        if (!j->results) {
            j->invalid_plan = 1;
            return;
        }
    }
    size_t n = strlen(s);
    int clipped = n > REPORT_LIMIT - j->result_len;
    if (clipped) {
        n = REPORT_LIMIT - j->result_len;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80)
            n--;
    }
    char *at = j->results + j->result_len;
    memcpy(at, s, n);
    if (clean)
        for (size_t i = 0; i < n; i++)
            if ((unsigned char)at[i] < 32)
                at[i] = ' ';
    j->result_len += n;
    j->results[j->result_len] = 0;
    if (clipped) {
        j->result_truncated = 1;
        memcpy(j->results + j->result_len, shortened, sizeof(shortened));
        j->result_len += sizeof(shortened) - 1;
    }
}
static void note(ze_folder_job *j, const char *path, const char *message) {
    append(j, path, 1);
    append(j, "\n  ", 0);
    append(j, message, 1);
    append(j, "\n", 0);
}
typedef struct {
    ze_folder_job *job;
    const char *path;
    int listed;
} Listing;
static void hit(void *context, const char *name, size_t count) {
    Listing *l = context;
    if (l->job->result_truncated)
        return;
    if (!l->listed) {
        append(l->job, l->path, 1);
        append(l->job, "\n", 0);
        l->listed = 1;
    }
    char total[48];
    snprintf(total, sizeof(total), "  (%zu)\n", count);
    append(l->job, "  ", 0);
    append(l->job, name, 1);
    append(l->job, total, 0);
}
static int cancelled(ze_folder_job *j) { return j->cancel && j->cancel(j->cancel_data); }
static EntrySearch search_for(ze_folder_job *j) {
    return (EntrySearch){.query = j->query,
                         .value = j->value,
                         .query_len = strlen(j->query),
                         .cancel = j->cancel,
                         .cancel_data = j->cancel_data};
}
static int add_match(ze_folder_job *j, ze_archive *zip) {
    if (j->match_count == j->match_capacity) {
        size_t cap = j->match_capacity ? 2 * j->match_capacity : 16;
        if (cap < j->match_count || cap > SIZE_MAX / sizeof(*j->matches))
            return 0;
        ZipMatch *p = realloc(j->matches, cap * sizeof(*p));
        if (!p)
            return 0;
        j->matches = p;
        j->match_capacity = cap;
    }
    char *path = ze_join_path("", zip->path);
    if (!path)
        return 0;
    j->matches[j->match_count++] = (ZipMatch){path, zip->version, zip->directory_crc, 0};
    return 1;
}
static void preview_zip(ze_folder_job *j, const char *path) {
    j->archives++;
    char error[512] = "";
    ze_archive *zip = ze_open(path, error, sizeof(error));
    if (!zip) {
        j->failed++;
        note(j, path, error);
        return;
    }
    Listing listing = {j, path, 0};
    EntrySearch s = search_for(j);
    s.preview = 1;
    s.hit = hit;
    s.hit_data = &listing;
    int ok = 1;
    for (size_t i = 0; ok && i < zip->count; i++) {
        ze_replacement edit = {0};
        ok = ze_scan_entry(zip, i, &edit, &s, error, sizeof(error));
        free(edit.data);
    }
    if (ok && s.changed && !add_match(j, zip)) {
        ok = 0;
        snprintf(error, sizeof(error), "Out of memory.");
    }
    if (ok) {
        j->counts.matches += s.counts.matches;
        j->counts.files += s.counts.files;
    } else if (!cancelled(j)) {
        j->invalid_plan = 1;
        note(j, path, error);
    }
    j->counts.skipped += s.counts.skipped;
    ze_close(zip);
}
typedef struct Dir {
    char *path;
    struct Dir *next;
} Dir;
typedef struct {
    ze_folder_job *job;
    const char *dir;
    Dir *todo;
} Walk;
static int push_dir(Walk *w, char *path) {
    Dir *d = malloc(sizeof(*d));
    if (!path || !d) {
        free(d);
        free(path);
        return 0;
    }
    *d = (Dir){path, w->todo};
    w->todo = d;
    return 1;
}
static int visit(const char *name, enum ze_file_kind kind, void *context) {
    Walk *w = context;
    if (cancelled(w->job))
        return 0;
    if (kind != ZE_DIR && (kind != ZE_FILE || !ze_zip_name(name)))
        return 1;
    char *path = ze_join_path(w->dir, name);
    if (kind == ZE_DIR)
        return push_dir(w, path);
    if (!path)
        return 0;
    preview_zip(w->job, path);
    free(path);
    return 1;
}
static int by_path(const void *a, const void *b) {
    return strcmp(((const ZipMatch *)a)->path, ((const ZipMatch *)b)->path);
}
void ze_preview_folder(ze_folder_job *j) {
    Walk w = {.job = j};
    if (!push_dir(&w, ze_join_path("", j->folder))) {
        j->invalid_plan = 1;
        return;
    }
    while (w.todo) {
        Dir *d = w.todo;
        w.todo = d->next;
        w.dir = d->path;
        char error[256] = "";
        if (!cancelled(j) && !ze_read_dir(w.dir, 0, visit, &w, error, sizeof(error)) &&
            !cancelled(j)) {
            j->failed++;
            if (!*error)
                j->invalid_plan = 1;
            note(j, w.dir, *error ? error : "Out of memory.");
        }
        free(d->path);
        free(d);
    }
    if (j->match_count > 1)
        qsort(j->matches, j->match_count, sizeof(*j->matches), by_path);
}
void ze_apply_folder(ze_folder_job *j) {
    if (j->invalid_plan || !j->value)
        return;
    j->counts = (SearchCounts){0};
    j->failed = j->saved = j->result_len = 0;
    j->result_truncated = 0;
    if (j->results)
        j->results[0] = 0;
    for (size_t i = 0; i < j->match_count && !cancelled(j); i++) {
        ZipMatch *match = &j->matches[i];
        char error[512] = "";
        ze_archive *zip = ze_open(match->path, error, sizeof(error));
        EntrySearch s = search_for(j);
        if (zip && (!ze_same_version(&zip->version, &match->version) ||
                    zip->directory_crc != match->directory_crc))
            snprintf(error, sizeof(error), "ZIP changed since preview");
        else if (zip && ze_rewrite(zip, ze_scan_entry, &s, error, sizeof(error))) {
            match->saved = 1;
            j->saved++;
            j->counts.matches += s.counts.matches;
            j->counts.files += s.counts.files;
            note(j, match->path, "Saved");
            ze_close(zip);
            continue;
        }
        if (!cancelled(j)) {
            j->failed++;
            note(j, match->path, error);
        }
        ze_close(zip);
    }
}
ZipMatch *ze_folder_open_match(ze_folder_job *j, const ze_archive *a) {
    if (a)
        for (size_t i = 0; i < j->match_count; i++) {
            ZipMatch *m = &j->matches[i];
            if (!strcmp(a->path, m->path) ||
                (a->version.device == m->version.device && a->version.inode == m->version.inode))
                return m;
        }
    return NULL;
}
void ze_folder_clear(ze_folder_job *j) {
    for (size_t i = 0; i < j->match_count; i++)
        free(j->matches[i].path);
    free(j->matches);
    free(j->results);
    *j = (ze_folder_job){0};
}
