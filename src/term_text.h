#ifndef ZEDIT_TERM_TEXT_H
#define ZEDIT_TERM_TEXT_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    size_t at, deleted, added, cursor, anchor, after;
    uint64_t before_id, after_id;
    char *bytes;
} term_change;
typedef struct {
    char *data;
    size_t len, cap, gap, cursor, anchor, top, left;
    uint64_t revision, committed, sequence;
    term_change undo[64];
    size_t history, applied, history_bytes;
} term_doc;
void td_load(term_doc *d, char *owned);
void td_clear(term_doc *d);
unsigned char td_byte(const term_doc *d, size_t pos);
char *td_string(term_doc *d);
char *td_slice(const term_doc *d, size_t from, size_t to);
int td_edit(term_doc *d, size_t from, size_t to, const char *text, size_t n, size_t after);
int td_undo(term_doc *d, int redo);
size_t td_prev(const term_doc *d, size_t pos);
size_t td_next(const term_doc *d, size_t pos);
size_t td_home(const term_doc *d, size_t pos);
size_t td_end(const term_doc *d, size_t pos);
size_t td_line(const term_doc *d, size_t start, int steps);
size_t td_column(const term_doc *d, size_t start, size_t pos);
size_t td_at_column(const term_doc *d, size_t start, size_t col);
int td_cell(const term_doc *d, size_t pos, size_t col, char bytes[5], size_t *n);
#endif
