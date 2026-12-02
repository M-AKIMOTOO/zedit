#define _XOPEN_SOURCE 700
#include "term_text.h"
#include "zip.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <wchar.h>
#endif

#define UNDO_BYTES (16u * 1024u * 1024u)
static void drop_last(term_doc *d) {
    term_change *c = &d->undo[--d->history];
    d->history_bytes -= c->deleted + c->added;
    free(c->bytes);
}
void td_clear(term_doc *d) {
    while (d->history)
        drop_last(d);
    free(d->data);
    *d = (term_doc){0};
}
void td_load(term_doc *d, char *owned) {
    td_clear(d);
    d->data = owned;
    if (owned)
        d->len = d->cap = d->gap = strlen(owned);
}
unsigned char td_byte(const term_doc *d, size_t pos) {
    return pos < d->len ? (unsigned char)d->data[pos < d->gap ? pos : pos + d->cap - d->len] : 0;
}
static void move_gap(term_doc *d, size_t at) {
    size_t space = d->cap - d->len;
    if (at < d->gap)
        memmove(d->data + at + space, d->data + at, d->gap - at);
    if (at > d->gap)
        memmove(d->data + d->gap, d->data + d->gap + space, at - d->gap);
    d->gap = at;
}
char *td_string(term_doc *d) {
    if (!d->data)
        return NULL;
    move_gap(d, d->len);
    d->data[d->len] = 0;
    return d->data;
}
static void copy_bytes(const term_doc *d, size_t from, size_t n, char *out) {
    size_t head = from < d->gap ? d->gap - from : 0;
    if (head > n)
        head = n;
    if (head)
        memcpy(out, d->data + from, head);
    if (n > head)
        memcpy(out + head, d->data + from + head + d->cap - d->len, n - head);
}
char *td_slice(const term_doc *d, size_t from, size_t to) {
    size_t n = to - from;
    char *s = malloc(n + 1);
    if (s) {
        copy_bytes(d, from, n, s);
        s[n] = 0;
    }
    return s;
}
static int splice(term_doc *d, size_t at, size_t removed, const char *text, size_t n) {
    size_t length = d->len - removed + n;
    if (length > d->cap || !d->data) {
        size_t cap = d->cap + d->cap / 2 + 256;
        if (cap < length)
            cap = length;
        if (cap > ZE_TEXT_LIMIT)
            cap = ZE_TEXT_LIMIT;
        char *p = realloc(d->data, cap + 1);
        if (!p)
            return 0;
        memmove(p + d->gap + cap - d->len, p + d->gap + d->cap - d->len, d->len - d->gap);
        d->data = p;
        d->cap = cap;
    }
    move_gap(d, at);
    if (n)
        memcpy(d->data + at, text, n);
    d->len = length;
    d->gap = at + n;
    if (d->top > at + removed)
        d->top = d->top - removed + n;
    else if (d->top > at)
        d->top = td_home(d, at);
    return 1;
}
int td_edit(term_doc *d, size_t from, size_t to, const char *text, size_t n, size_t after) {
    if (from > to || to > d->len || n > ZE_TEXT_LIMIT - (d->len - (to - from)))
        return 0;
    if (from == to && !n)
        return 1;
    size_t removed = to - from, cost = removed + n;
    term_change c = {.at = from,
                     .deleted = removed,
                     .added = n,
                     .cursor = d->cursor,
                     .anchor = d->anchor,
                     .after = after,
                     .before_id = d->revision,
                     .after_id = d->sequence + 1};
    if (cost <= UNDO_BYTES) {
        c.bytes = malloc(cost);
        if (!c.bytes)
            return 0;
        copy_bytes(d, from, removed, c.bytes);
        if (n)
            memcpy(c.bytes + removed, text, n);
    }
    if (!splice(d, from, removed, text, n)) {
        free(c.bytes);
        return 0;
    }
    while (d->history > d->applied)
        drop_last(d);
    if (!c.bytes) {
        while (d->history)
            drop_last(d);
    } else {
        while (d->history && (d->history == 64 || d->history_bytes + cost > UNDO_BYTES)) {
            d->history_bytes -= d->undo[0].deleted + d->undo[0].added;
            free(d->undo[0].bytes);
            memmove(d->undo, d->undo + 1, (--d->history) * sizeof(c));
        }
        d->undo[d->history++] = c;
        d->history_bytes += cost;
    }
    d->applied = d->history;
    d->revision = ++d->sequence;
    d->cursor = d->anchor = after;
    return 1;
}
int td_undo(term_doc *d, int redo) {
    if (redo ? d->applied == d->history : d->applied == 0)
        return 0;
    term_change *c = &d->undo[redo ? d->applied : d->applied - 1];
    if (redo) {
        if (!splice(d, c->at, c->deleted, c->bytes + c->deleted, c->added))
            return 0;
        d->applied++;
        d->revision = c->after_id;
        d->cursor = d->anchor = c->after;
    } else {
        if (!splice(d, c->at, c->added, c->bytes, c->deleted))
            return 0;
        d->applied--;
        d->revision = c->before_id;
        d->cursor = c->cursor;
        d->anchor = c->anchor;
    }
    return 1;
}
size_t td_prev(const term_doc *d, size_t p) {
    if (p)
        do {
            p--;
        } while (p && (td_byte(d, p) & 0xc0) == 0x80);
    return p;
}
size_t td_next(const term_doc *d, size_t p) {
    if (p < d->len)
        do {
            p++;
        } while (p < d->len && (td_byte(d, p) & 0xc0) == 0x80);
    return p;
}
size_t td_home(const term_doc *d, size_t p) {
    while (p && td_byte(d, p - 1) != '\n')
        p--;
    return p;
}
size_t td_end(const term_doc *d, size_t p) {
    if (p >= d->len)
        return d->len;
    if (p < d->gap) {
        const char *lf = memchr(d->data + p, '\n', d->gap - p);
        if (lf)
            return (size_t)(lf - d->data);
        p = d->gap;
    }
    const char *start = d->data + (d->cap - d->len) + p;
    const char *lf = memchr(start, '\n', d->len - p);
    return lf ? p + (size_t)(lf - start) : d->len;
}
size_t td_line(const term_doc *d, size_t start, int steps) {
    while (steps < 0 && start) {
        start = td_home(d, start - 1);
        steps++;
    }
    while (steps > 0) {
        size_t end = td_end(d, start);
        if (end == d->len)
            break;
        start = end + 1;
        steps--;
    }
    return start;
}
static int cell_width(uint32_t c) {
#ifdef _WIN32
    if (c > 0xffff)
        return (c >= 0x1f000 && c <= 0x1faff) || c >= 0x20000 ? 2 : 1;
    WORD type = 0;
    wchar_t ch = (wchar_t)c;
    GetStringTypeW(CT_CTYPE3, &ch, 1, &type);
    if (type & (C3_NONSPACING | C3_DIACRITIC))
        return 0;
    return type & (C3_FULLWIDTH | C3_IDEOGRAPH) ? 2 : 1;
#else
    return wcwidth((wchar_t)c);
#endif
}
/* Visible control characters never reach the terminal interpreter. */
int td_cell(const term_doc *d, size_t pos, size_t col, char buf[5], size_t *n) {
    unsigned char b = td_byte(d, pos);
    *n = 1;
    buf[0] = (char)b;
    buf[1] = 0;
    if (b == '\t')
        return 8 - (int)(col % 8);
    if (b < 32 || b == 127) {
        buf[0] = '?';
        return 1;
    }
    if (b < 128)
        return 1;
    size_t len = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
    if (b < 0xc2 || b > 0xf4 || len > d->len - pos) {
        buf[0] = '?';
        return 1;
    }
    uint32_t c = b & (0x7fu >> len);
    for (size_t i = 1; i < len; i++) {
        unsigned char next = td_byte(d, pos + i);
        if ((next & 0xc0) != 0x80) {
            buf[0] = '?';
            buf[1] = 0;
            return 1;
        }
        buf[i] = (char)next;
        c = (c << 6) | (next & 63);
    }
    *n = len;
    buf[len] = 0;
    if ((len == 3 && c < 0x800) || (len == 4 && c < 0x10000) || c > 0x10ffff ||
        (c >= 0xd800 && c <= 0xdfff)) {
        buf[0] = '?';
        buf[1] = 0;
        return 1;
    }
    int width = cell_width(c);
    if (width < 0 || (c >= 0x80 && c < 0xa0)) {
        buf[0] = '?';
        buf[1] = 0;
        return 1;
    }
    return width;
}
size_t td_column(const term_doc *d, size_t start, size_t pos) {
    size_t col = 0, n;
    char bytes[5];
    for (; start < pos; start += n)
        col += (size_t)td_cell(d, start, col, bytes, &n);
    return col;
}
size_t td_at_column(const term_doc *d, size_t start, size_t col) {
    size_t x = 0, n;
    char bytes[5];
    while (start < d->len && td_byte(d, start) != '\n') {
        x += (size_t)td_cell(d, start, x, bytes, &n);
        if (x > col)
            break;
        start += n;
    }
    return start;
}
