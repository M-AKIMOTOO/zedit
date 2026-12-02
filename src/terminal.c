#include "terminal.h"
#include "term_io.h"
#include "term_text.h"
#include "paths.h"
#include "search.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

enum { BODY, LIST, FIND, REPLACE };
enum {
    OPEN,
    SAVE,
    SAVE_AS,
    SEARCH,
    SUBST,
    HELP,
    QUIT,
    NEXT,
    PREVIOUS,
    SCOPE,
    REPLACE_ONE,
    REPLACE_ALL,
    FOLDER_FIND,
    FOLDER_REPLACE,
    CLOSE_SEARCH
};
typedef struct {
    int x, y, width, action;
} Button;
typedef struct {
    ze_archive *zip;
    term_doc doc, query, value;
    int row, list_top, focus, search, all, done, drag, scroll_list, scroll_text;
    int cols, rows, split, first, height, cx, cy, goal_col;
    int bom, newline;
    char message[512], readonly[256], *clipboard;
    tbuf frame;
    Button buttons[20];
    size_t nbuttons;
} App;

static char *dupstr(const char *s) {
    size_t n = strlen(s) + 1;
    char *out = malloc(n);
    if (out)
        memcpy(out, s, n);
    return out;
}
static const char *base_name(const char *path) {
    const char *name = path;
    for (const char *p = path; *p; p++)
        if (*p == '/'
#ifdef _WIN32
            || *p == '\\'
#endif
        )
            name = p + 1;
    return name;
}
static char *parent_dir(const char *path) {
    const char *name = base_name(path);
    if (name == path)
        return dupstr(".");
    size_t n = (size_t)(name - path);
    while (n > 1 && (path[n - 1] == '/'
#ifdef _WIN32
                     || path[n - 1] == '\\'
#endif
                     )) {
#ifdef _WIN32
        if (n == 3 && path[1] == ':')
            break;
#endif
        n--;
    }
    char *dir = malloc(n + 1);
    if (dir) {
        memcpy(dir, path, n);
        dir[n] = 0;
    }
    return dir;
}
static size_t low(const term_doc *d) { return d->cursor < d->anchor ? d->cursor : d->anchor; }
static size_t high(const term_doc *d) { return d->cursor > d->anchor ? d->cursor : d->anchor; }
static int dirty(const App *a) { return ze_dirty(a->zip) || a->doc.revision != a->doc.committed; }
static void message(App *a, const char *s) { snprintf(a->message, sizeof(a->message), "%s", s); }
static void at(App *a, int x, int y) { tb_fmt(&a->frame, "\033[%d;%dH", y + 1, x + 1); }
static void row_start(App *a, int y, const char *style) {
    at(a, 0, y);
    tb_put(&a->frame, style);
    tb_put(&a->frame, "\033[K");
}
static void spaces(tbuf *out, int n) {
    while (n-- > 0)
        tb_append(out, " ", 1);
}

/* Return the number of terminal cells drawn. Archive names and text always pass through this
 * renderer. */
static int segment(App *a, const term_doc *d, size_t pos, size_t end, size_t skip, int width,
                   int selection, const char *style) {
    if (width <= 0)
        return 0;
    size_t col = 0, from = low(d), to = high(d);
    int used = 0, highlight = 0;
    while (pos < end && col < skip + (size_t)width) {
        char bytes[5];
        size_t n;
        int cells = td_cell(d, pos, col, bytes, &n);
        size_t next = col + (size_t)cells;
        if (next > skip || (!cells && col >= skip && used)) {
            int mark = selection && pos >= from && pos < to;
            if (mark != highlight) {
                tb_put(&a->frame, mark ? "\033[7m" : "\033[0m");
                if (!mark)
                    tb_put(&a->frame, style);
                highlight = mark;
            }
            int visible = cells;
            if (col < skip)
                visible = (int)(next - skip);
            if (visible > width - used)
                visible = width - used;
            if (td_byte(d, pos) == '\t' || visible != cells)
                spaces(&a->frame, visible);
            else
                tb_put(&a->frame, bytes);
            used += visible;
        }
        col = next;
        pos += n;
    }
    if (highlight) {
        tb_put(&a->frame, "\033[0m");
        tb_put(&a->frame, style);
    }
    return used;
}
static int label(App *a, int x, int y, int width, const char *text, const char *style) {
    if (!text || x >= a->cols || y < 0 || y >= a->rows || width <= 0)
        return 0;
    if (width > a->cols - x)
        width = a->cols - x;
    term_doc s = {.data = (char *)text, .len = strlen(text)};
    s.cap = s.len;
    at(a, x, y);
    tb_put(&a->frame, style);
    return segment(a, &s, 0, s.len, 0, width, 0, style);
}
static int button(App *a, int x, int y, const char *name, int action) {
    int width = (int)strlen(name);
    if (x + width > a->cols)
        return a->cols;
    label(a, x, y, width, name, "\033[1;37;44m");
    a->buttons[a->nbuttons++] = (Button){x, y, width, action};
    return x + width + 1;
}
static void visible(App *a) {
    if (!a->scroll_list && a->row < a->list_top)
        a->list_top = a->row;
    if (!a->scroll_list && a->row - a->list_top >= a->height)
        a->list_top = a->row - a->height + 1;
    if (a->list_top < 0)
        a->list_top = 0;
    term_doc *d = &a->doc;
    if (!d->data)
        return;
    if (d->cursor < d->top) {
        if (a->scroll_text)
            return;
        d->top = td_home(d, d->cursor);
    }
    size_t start = d->top;
    int line = 0;
    for (; line < a->height; line++) {
        size_t end = td_end(d, start);
        if (d->cursor <= end)
            break;
        start = end + 1;
    }
    if (line >= a->height) {
        if (a->scroll_text)
            return;
        start = td_home(d, d->cursor);
        d->top = td_line(d, start, 1 - a->height);
        line = a->height - 1;
    }
    size_t col = td_column(d, start, d->cursor);
    int width = a->cols - a->split - 1;
    if (col < d->left)
        d->left = col;
    if (col >= d->left + (size_t)width)
        d->left = col - (size_t)width + 1;
    if (a->focus == BODY) {
        a->cx = a->split + 1 + (int)(col - d->left);
        a->cy = a->first + line;
    }
}
static void field(App *a, term_doc *d, const char *title, int y, int focused) {
    const char *style = focused ? "\033[30;47m" : "\033[0m";
    row_start(a, y, style);
    int x = label(a, 0, y, a->cols, title, style), width = a->cols - x;
    if (width < 1)
        return;
    size_t col = td_column(d, 0, d->cursor);
    if (col < d->left)
        d->left = col;
    if (col >= d->left + (size_t)width)
        d->left = col - (size_t)width + 1;
    segment(a, d, 0, d->len, d->left, width, focused, style);
    if (focused) {
        a->cx = x + (int)(col - d->left);
        a->cy = y;
    }
}
static void layout(App *a) {
    tio_size(&a->cols, &a->rows);
    a->split = a->cols / 4;
    if (a->split > 34)
        a->split = 34;
    if (a->split < 12)
        a->split = 12;
    a->first = 2 + (a->search ? a->search + 1 : 0);
    a->height = a->rows - a->first - 2;
}
static void draw(App *a) {
    layout(a);
    tb_reset(&a->frame);
    tb_put(&a->frame, "\033[?25l\033[0m");
    a->cx = a->cy = -1;
    a->nbuttons = 0;
    if (a->cols < 36 || a->height < 1) {
        tb_put(&a->frame, "\033[2J");
        label(a, 0, 0, a->cols, "Enlarge terminal (36 x 9) or Ctrl+Q", "\033[0m");
        return;
    }
    visible(a);
    row_start(a, 0, "\033[1;37;44m");
    int x = label(a, 0, 0, a->cols, dirty(a) ? " zedit * " : " zedit   ", "\033[1;37;44m");
    x = button(a, x, 0, "Open ZIP", OPEN);
    x = button(a, x, 0, "Save", SAVE);
    x = button(a, x, 0, "Save As", SAVE_AS);
    x = button(a, x, 0, "Find", SEARCH);
    x = button(a, x, 0, "Replace", SUBST);
    x = button(a, x, 0, "Help", HELP);
    button(a, x, 0, "Quit", QUIT);
    if (a->search) {
        field(a, &a->query, "Find: ", 1, a->focus == FIND);
        if (a->search == 2)
            field(a, &a->value, "Replace: ", 2, a->focus == REPLACE);
        int y = a->first - 2;
        row_start(a, y, "\033[0m");
        x = button(a, 0, y, a->all ? "All ZIP entries" : "Current entry", SCOPE);
        x = button(a, x, y, "Previous", PREVIOUS);
        x = button(a, x, y, "Next", NEXT);
        if (a->search == 2) {
            x = button(a, x, y, "Replace", REPLACE_ONE);
            x = button(a, x, y, "Replace All", REPLACE_ALL);
        }
        x = button(a, x, y, "Find Folder", FOLDER_FIND);
        if (a->search == 2)
            x = button(a, x, y, "Replace Folder", FOLDER_REPLACE);
        button(a, x, y, "Close", CLOSE_SEARCH);
    }
    int header = a->first - 1;
    row_start(a, header, "\033[0;36m");
    char count[48];
    snprintf(count, sizeof(count), " Entries (%zu)", a->zip ? a->zip->count : 0);
    label(a, 0, header, a->split, count, a->focus == LIST ? "\033[1;36m" : "\033[0;36m");
    label(a, a->split + 1, header, a->cols - a->split - 1,
          a->zip ? base_name(a->zip->path) : "ZIP text editor", "\033[1;36m");
    size_t pos = a->doc.top;
    for (int y = 0; y < a->height; y++) {
        int screen = a->first + y;
        row_start(a, screen, "\033[0m");
        size_t i = (size_t)a->list_top + (size_t)y;
        if (a->zip && i < a->zip->count) {
            int sel = (int)i == a->row;
            const char *style =
                sel ? (a->focus == LIST ? "\033[1;30;46m" : "\033[30;47m") : "\033[0m";
            const ze_entry *f = &a->zip->entries[i];
            label(a, 0, screen, 2,
                  (f->dirty || (sel && a->doc.revision != a->doc.committed)) ? "* " : "  ", style);
            int n = label(a, 2, screen, a->split - 2, f->name, style);
            if (sel)
                spaces(&a->frame, a->split - 2 - n);
        }
        label(a, a->split, screen, 1, "|", "\033[0;36m");
        tb_put(&a->frame, "\033[0m");
        if (a->doc.data && pos <= a->doc.len) {
            size_t end = td_end(&a->doc, pos);
            segment(a, &a->doc, pos, end, a->doc.left, a->cols - a->split - 1, 1, "\033[0m");
            pos = end + 1;
        } else if (y == 0)
            label(a, a->split + 2, screen, a->cols - a->split - 2, a->readonly, "\033[2m");
    }
    int sy = a->rows - 2;
    row_start(a, sy, "\033[0;30;47m");
    if (*a->message)
        label(a, 1, sy, a->cols - 1, a->message, "\033[30;47m");
    else if (a->zip && a->row >= 0) {
        char encoding[56];
        snprintf(encoding, sizeof(encoding), " UTF-8%s %s | ", a->bom ? " BOM" : "",
                 a->newline == 1   ? "CRLF"
                 : a->newline == 2 ? "CR"
                                   : "LF");
        x = label(a, 0, sy, a->cols, a->doc.data ? encoding : " Read only | ", "\033[30;47m");
        label(a, x, sy, a->cols - x, a->zip->entries[a->row].name, "\033[30;47m");
    } else
        label(a, 1, sy, a->cols - 1, "Open a ZIP to choose a text file.", "\033[30;47m");
    row_start(a, a->rows - 1, "\033[0m");
    const char *hint = a->search
                           ? "F6 Scope  F3 Next  F7 Replace  F8 All  F9/F10 Folder  Esc Close"
                           : "^O Open  ^S Save  F2 Save As  F5 Panes  ^F Find  F1 Help  ^Q Quit";
    label(a, 0, a->rows - 1, a->cols, hint, "\033[0m");
}
static void present(App *a) {
    tb_put(&a->frame, "\033[0m");
    if (a->cx >= 0 && a->cy >= 0 && a->cx < a->cols && a->cy < a->rows) {
        at(a, a->cx, a->cy);
        tb_put(&a->frame, "\033[?25h");
    }
    if (a->frame.failed || !tio_write(a->frame.data, a->frame.len))
        a->done = 1;
}
static int commit(App *a) {
    if (!a->doc.data || a->doc.revision == a->doc.committed)
        return 1;
    if (!ze_set_text(a->zip, (size_t)a->row, td_string(&a->doc), a->message, sizeof(a->message)))
        return 0;
    a->doc.committed = a->doc.revision;
    return 1;
}
static int select_entry(App *a, int index, char *owned) {
    if (!a->zip || index < 0 || (size_t)index >= a->zip->count || !commit(a)) {
        free(owned);
        return 0;
    }
    a->readonly[0] = 0;
    if (!owned)
        owned = ze_text(a->zip, (size_t)index, a->readonly, sizeof(a->readonly));
    td_load(&a->doc, owned);
    a->scroll_text = a->scroll_list = 0;
    a->row = index;
    a->goal_col = -1;
    a->message[0] = 0;
    a->bom = a->zip->entries[index].bom;
    a->newline = a->zip->entries[index].newline;
    if (!owned)
        a->focus = LIST;
    return 1;
}
static int open_archive(App *a, const char *path, int preferred) {
    ze_archive *zip = ze_open(path, a->message, sizeof(a->message));
    if (!zip)
        return 0;
    td_clear(&a->doc);
    ze_close(a->zip);
    a->zip = zip;
    a->row = -1;
    a->list_top = 0;
    a->message[0] = 0;
    a->readonly[0] = 0;
    int index = preferred;
    if (index < 0 || (size_t)index >= zip->count) {
        index = 0;
        while ((size_t)index < zip->count && zip->entries[index].directory)
            index++;
        if ((size_t)index == zip->count)
            index = 0;
    }
    if (zip->count)
        select_entry(a, index, NULL);
    a->focus = a->doc.data ? BODY : LIST;
    return 1;
}
static int edit_selection(App *a, term_doc *d, const char *s, size_t n) {
    size_t start = low(d);
    if (!td_edit(d, start, high(d), s, n, start + n)) {
        message(a, "Edit exceeds 32 MiB or memory is full.");
        return 0;
    }
    a->goal_col = -1;
    a->message[0] = 0;
    return 1;
}
static void insert_text(App *a, term_doc *d, const char *s, size_t n, int single) {
    if (!n)
        return;
    if (!ze_utf8((const unsigned char *)s, n)) {
        message(a, "Input is not UTF-8.");
        return;
    }
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 32 && s[i] != '\t' && s[i] != '\r' && s[i] != '\n' &&
            s[i] != '\f') {
            message(a, "Paste contains binary data.");
            return;
        }
    if (single && (memchr(s, '\r', n) || memchr(s, '\n', n))) {
        message(a, "This field accepts one line.");
        return;
    }
    if (!memchr(s, '\r', n)) {
        edit_selection(a, d, s, n);
        return;
    }
    char *out = malloc(n);
    if (!out) {
        message(a, "Out of memory.");
        return;
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\r') {
            if (i + 1 < n && s[i + 1] == '\n')
                i++;
            out[k++] = '\n';
        } else
            out[k++] = s[i];
    }
    edit_selection(a, d, out, k);
    free(out);
}
static void move_to(term_doc *d, size_t pos, int extend) {
    d->cursor = pos;
    if (!extend)
        d->anchor = pos;
}
static int word(unsigned char c) { return c >= 128 || isalnum(c) || c == '_'; }
static void document_key(App *a, term_doc *d, term_event ev, int single) {
    int k = ev.key, shift = ev.mods & TM_SHIFT, ctrl = ev.mods & TM_CTRL;
    size_t p = d->cursor;
    if (k == TK_TEXT || k == TK_PASTE) {
        insert_text(a, d, ev.text, ev.len, single);
        return;
    }
    if (k == 1) {
        d->anchor = 0;
        d->cursor = d->len;
        return;
    }
    if (k == 3 || k == 24) {
        if (low(d) == high(d))
            return;
        char *clip = td_slice(d, low(d), high(d));
        if (!clip) {
            message(a, "Out of memory.");
            return;
        }
        free(a->clipboard);
        a->clipboard = clip;
        tio_copy(clip);
        if (k == 24)
            edit_selection(a, d, "", 0);
        else
            message(a, "Selection copied.");
        return;
    }
    if (k == 22) {
        char *system = tio_clipboard();
        const char *s = system ? system : a->clipboard;
        if (s)
            insert_text(a, d, s, strlen(s), single);
        else
            message(a, "Use the terminal's Paste command.");
        free(system);
        return;
    }
    if (k == 26 || k == 25) {
        if (!td_undo(d, k == 25 || shift))
            message(a, "No further history.");
        else
            a->message[0] = 0;
        return;
    }
    if (k == TK_BACKSPACE || k == TK_DELETE) {
        if (d->anchor == p)
            d->anchor = k == TK_BACKSPACE ? td_prev(d, p) : td_next(d, p);
        edit_selection(a, d, "", 0);
        return;
    }
    if (k == TK_ENTER) {
        if (!single)
            edit_selection(a, d, "\n", 1);
        return;
    }
    if (k == TK_TAB) {
        if (!single)
            edit_selection(a, d, "\t", 1);
        return;
    }
    if (k == 4 && !single) {
        size_t start = td_home(d, p), end = td_end(d, p), n = end - start;
        char *line = td_slice(d, start, end);
        if (!line) {
            message(a, "Out of memory.");
            return;
        }
        char *copy = realloc(line, n + 2);
        if (!copy) {
            free(line);
            message(a, "Out of memory.");
            return;
        }
        memmove(copy + 1, copy, n);
        copy[0] = '\n';
        if (!td_edit(d, end, end, copy, n + 1, end + 1 + p - start))
            message(a, "Line exceeds text limit.");
        free(copy);
        return;
    }
    if (k == TK_UP || k == TK_DOWN || k == TK_PGUP || k == TK_PGDN) {
        if (single)
            return;
        size_t start = td_home(d, p);
        if (a->goal_col < 0)
            a->goal_col = (int)td_column(d, start, p);
        int step = k == TK_UP ? -1 : k == TK_DOWN ? 1 : k == TK_PGUP ? -a->height : a->height;
        p = td_at_column(d, td_line(d, start, step), (size_t)a->goal_col);
    } else {
        a->goal_col = -1;
        if (k == TK_HOME)
            p = ctrl ? 0 : td_home(d, p);
        else if (k == TK_END)
            p = ctrl ? d->len : td_end(d, p);
        else if (k == TK_LEFT) {
            if (!shift && low(d) != high(d))
                p = low(d);
            else if (ctrl) {
                while (p && !word(td_byte(d, td_prev(d, p))))
                    p = td_prev(d, p);
                while (p && word(td_byte(d, td_prev(d, p))))
                    p = td_prev(d, p);
            } else
                p = td_prev(d, p);
        } else if (k == TK_RIGHT) {
            if (!shift && low(d) != high(d))
                p = high(d);
            else if (ctrl) {
                while (p < d->len && word(td_byte(d, p)))
                    p = td_next(d, p);
                while (p < d->len && !word(td_byte(d, p)))
                    p = td_next(d, p);
            } else
                p = td_next(d, p);
        } else
            return;
    }
    move_to(d, p, shift);
}

static void dialog_start(App *a, const char *title) {
    layout(a);
    tb_reset(&a->frame);
    tb_put(&a->frame, "\033[?25l\033[0m\033[2J");
    a->cx = a->cy = -1;
    a->nbuttons = 0;
    row_start(a, 0, "\033[1;37;44m");
    label(a, 1, 0, a->cols - 1, title, "\033[1;37;44m");
}
static int clicked(const App *a, term_event ev) {
    if (ev.key == TK_MOUSE && ev.mouse == M_DOWN)
        for (size_t i = 0; i < a->nbuttons; i++) {
            const Button *b = &a->buttons[i];
            if (ev.y == b->y && ev.x >= b->x && ev.x < b->x + b->width)
                return b->action;
        }
    return -1;
}
static int choice(App *a, const char *question, int unsaved) {
    while (!a->done) {
        dialog_start(a, question);
        int x = button(a, 0, 2, unsaved ? "[S] Save" : "[Y] Overwrite", unsaved ? 's' : 'y');
        if (unsaved)
            x = button(a, x, 2, "[D] Discard", 'd');
        button(a, x, 2, "[Esc] Cancel", 'c');
        present(a);
        term_event e = tio_event(-1);
        if (e.key == TK_EOF) {
            a->done = 1;
            break;
        }
        if (e.key == TK_ESC || e.key == TK_ENTER)
            break;
        int c = clicked(a, e);
        if (e.key == TK_TEXT && e.len == 1)
            c = tolower((unsigned char)e.text[0]);
        if (c == 'c' || c == 'n')
            break;
        if (unsaved ? (c == 's' || c == 'd') : c == 'y')
            return c;
    }
    return 0;
}
static int report_view(App *a, const char *title, const char *summary, const char *text,
                       int allow_apply) {
    term_doc view = {.data = (char *)text, .len = strlen(text)};
    view.cap = view.len;
    size_t top = 0, left = 0;
    while (!a->done) {
        dialog_start(a, title);
        label(a, 0, 1, a->cols, summary, "\033[1m");
        int height = a->rows > 4 ? a->rows - 4 : 1;
        size_t pos = top;
        for (int i = 0; i < height && pos <= view.len; i++) {
            size_t end = td_end(&view, pos);
            at(a, 0, i + 2);
            tb_put(&a->frame, "\033[0m");
            segment(a, &view, pos, end, left, a->cols, 0, "\033[0m");
            pos = end + 1;
        }
        int x = button(a, 0, a->rows - 1, "[Esc] Close", 0);
        if (allow_apply)
            x = button(a, x, a->rows - 1, "[Y] Replace and Save", 1);
        label(a, x, a->rows - 1, a->cols - x, "Arrows / PgUp / PgDn to scroll", "\033[0m");
        present(a);
        term_event e = tio_event(-1);
        int hit = clicked(a, e);
        if (e.key == TK_EOF) {
            a->done = 1;
            break;
        }
        if (e.key == TK_ESC || e.key == TK_ENTER || hit == 0)
            break;
        if (allow_apply && (hit == 1 || (e.key == TK_TEXT && e.len == 1 &&
                                         tolower((unsigned char)*e.text) == 'y')))
            return 1;
        int delta = 0;
        if (e.key == TK_PGDN)
            delta = height;
        if (e.key == TK_PGUP)
            delta = -height;
        if (e.key == TK_DOWN)
            delta = 1;
        if (e.key == TK_UP)
            delta = -1;
        if (e.key == TK_MOUSE && e.mouse == M_WHEEL_UP)
            delta = -3;
        if (e.key == TK_MOUSE && e.mouse == M_WHEEL_DOWN)
            delta = 3;
        if (delta)
            top = td_line(&view, top, delta);
        if (e.key == TK_HOME)
            top = left = 0;
        if (e.key == TK_END)
            top = td_line(&view, td_home(&view, view.len), 1 - height);
        if (e.key == TK_RIGHT && left < view.len)
            left += 8;
        if (e.key == TK_LEFT)
            left = left > 8 ? left - 8 : 0;
    }
    return 0;
}

enum { PICK_OPEN, PICK_SAVE, PICK_FOLDER };
typedef struct {
    char *name;
    enum ze_file_kind kind;
} FileRow;
typedef struct {
    FileRow *rows;
    size_t count, cap;
    int mode;
} FileList;
static int add_file(const char *name, enum ze_file_kind kind, void *context) {
    FileList *list = context;
    if (kind != ZE_DIR && (kind != ZE_FILE || list->mode == PICK_FOLDER || !ze_zip_name(name)))
        return 1;
    if (list->count == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 32;
        if (cap > SIZE_MAX / sizeof(*list->rows))
            return 0;
        FileRow *p = realloc(list->rows, cap * sizeof(*p));
        if (!p)
            return 0;
        list->rows = p;
        list->cap = cap;
    }
    char *s = dupstr(name);
    if (!s)
        return 0;
    list->rows[list->count++] = (FileRow){s, kind};
    return 1;
}
static int by_file(const void *a, const void *b) {
    const FileRow *left = a, *right = b;
    if (left->kind != right->kind)
        return left->kind == ZE_DIR ? -1 : 1;
    return strcmp(left->name, right->name);
}
static void files_clear(FileList *list) {
    for (size_t i = 0; i < list->count; i++)
        free(list->rows[i].name);
    free(list->rows);
    list->rows = NULL;
    list->count = list->cap = 0;
}
static char *file_path(const char *dir, const char *name) {
    if (*name == '/'
#ifdef _WIN32
        || *name == '\\' || (isalpha((unsigned char)*name) && name[1] == ':')
#endif
    )
        return dupstr(name);
    return ze_join_path(dir, name);
}
static int set_field(term_doc *field, const char *s) {
    char *owned = dupstr(s);
    if (!owned)
        return 0;
    td_load(field, owned);
    field->cursor = field->len;
    return 1;
}
static char *pick_path(App *a, int mode) {
    char *start = a->zip ? parent_dir(a->zip->path) : dupstr(".");
    char *dir = start ? ze_absolute_dir(start) : NULL;
    free(start);
    FileList list = {.mode = mode};
    term_doc path = {0};
    char *result = NULL;
    if (!dir || !set_field(&path, mode == PICK_SAVE && a->zip ? base_name(a->zip->path) : "")) {
        message(a, "Cannot open the file chooser.");
        goto finish;
    }
    const char *title = mode == PICK_OPEN   ? "Open ZIP"
                        : mode == PICK_SAVE ? "Save ZIP As"
                                            : "Choose a ZIP folder";
    int in_list = 0, reload = 1;
    size_t selected = 0, top = 0;
    char status[256] = "";
    while (!a->done) {
        if (reload) {
            files_clear(&list);
            selected = top = 0;
            reload = 0;
            status[0] = 0;
            if (!add_file("..", ZE_DIR, &list) ||
                !ze_read_dir(dir, 1, add_file, &list, status, sizeof(status))) {
                if (!*status)
                    snprintf(status, sizeof(status), "Unable to list all files.");
            }
            if (list.count > 2)
                qsort(list.rows + 1, list.count - 1, sizeof(*list.rows), by_file);
        }
        dialog_start(a, title);
        field(a, &path, "Path: ", 1, !in_list);
        label(a, 0, 2, a->cols, dir, "\033[36m");
        size_t h = a->rows > 5 ? (size_t)a->rows - 5 : 1;
        if (selected < top)
            top = selected;
        if (selected >= top + h)
            top = selected - h + 1;
        for (size_t n = 0; n < h && top + n < list.count; n++) {
            FileRow *file = &list.rows[top + n];
            int y = 3 + (int)n;
            const char *style = in_list && top + n == selected ? "\033[30;47m" : "\033[0m";
            row_start(a, y, style);
            label(a, 0, y, 2, file->kind == ZE_DIR ? "/ " : "  ", style);
            label(a, 2, y, a->cols - 2, file->name, style);
        }
        label(a, 0, a->rows - 2, a->cols,
              *status ? status : "Tab switches between the path and list. Enter opens a directory.",
              "\033[0m");
        int x = button(a, 0, a->rows - 1, "[Enter] Select", 1);
        if (mode == PICK_FOLDER)
            x = button(a, x, a->rows - 1, "[F2] Use this folder", 2);
        button(a, x, a->rows - 1, "[Esc] Cancel", 0);
        present(a);
        term_event e = tio_event(-1);
        int hit = clicked(a, e);
        if (e.key == TK_EOF) {
            a->done = 1;
            break;
        }
        if (e.key == TK_ESC || hit == 0)
            break;
        if (mode == PICK_FOLDER && (e.key == TK_F2 || hit == 2)) {
            result = dupstr(dir);
            break;
        }
        if (e.key == TK_TAB) {
            in_list = !in_list;
            continue;
        }
        if (e.key == TK_MOUSE && e.mouse == M_DOWN && e.y == 1) {
            in_list = 0;
            move_to(&path, td_at_column(&path, 0, path.left + (size_t)(e.x > 6 ? e.x - 6 : 0)),
                    e.mods & TM_SHIFT);
            continue;
        }
        int step = 0;
        if (e.key == TK_UP)
            step = -1;
        else if (e.key == TK_DOWN)
            step = 1;
        else if (e.key == TK_PGUP)
            step = -(int)h;
        else if (e.key == TK_PGDN)
            step = (int)h;
        else if (e.key == TK_MOUSE && e.mouse == M_WHEEL_UP)
            step = -3;
        else if (e.key == TK_MOUSE && e.mouse == M_WHEEL_DOWN)
            step = 3;
        if (step) {
            if (!in_list) {
                in_list = 1;
                continue;
            }
            if (step < 0)
                selected = (size_t)-step > selected ? 0 : selected - (size_t)-step;
            else if (list.count)
                selected =
                    selected + (size_t)step < list.count ? selected + (size_t)step : list.count - 1;
            continue;
        }
        if (e.key == TK_MOUSE && e.mouse == M_DOWN && e.y >= 3 && e.y < 3 + (int)h) {
            size_t i = top + (size_t)(e.y - 3);
            if (i < list.count) {
                in_list = 1;
                selected = i;
            }
            continue;
        }
        if (in_list && e.key == TK_HOME) {
            selected = 0;
            continue;
        }
        if (in_list && e.key == TK_END) {
            if (list.count)
                selected = list.count - 1;
            continue;
        }
        if (e.key != TK_ENTER && hit != 1) {
            if (!in_list)
                document_key(a, &path, e, 1);
            continue;
        }
        const char *name = in_list && list.count ? list.rows[selected].name : td_string(&path);
        if (!*name && mode != PICK_FOLDER) {
            in_list = 1;
            continue;
        }
        char *candidate = *name ? file_path(dir, name) : dupstr(dir);
        if (!candidate) {
            snprintf(status, sizeof(status), "Out of memory.");
            continue;
        }
        enum ze_file_kind kind = ze_path_kind(candidate);
        if (kind == ZE_DIR) {
            char *next = ze_absolute_dir(candidate);
            free(candidate);
            if (!next) {
                snprintf(status, sizeof(status), "Cannot open directory.");
                continue;
            }
            if (mode == PICK_FOLDER && !in_list) {
                result = next;
                break;
            }
            free(dir);
            dir = next;
            reload = 1;
            if (!set_field(&path, mode == PICK_SAVE && a->zip ? base_name(a->zip->path) : ""))
                break;
        } else if (mode == PICK_SAVE || (mode == PICK_OPEN && kind == ZE_FILE)) {
            result = candidate;
            break;
        } else {
            free(candidate);
            snprintf(status, sizeof(status), "%s",
                     mode == PICK_FOLDER ? "Directory not found." : "File not found.");
        }
    }
finish:
    files_clear(&list);
    free(dir);
    td_clear(&path);
    return result;
}
static int save_archive(App *a, int as) {
    if (!a->zip) {
        message(a, "Open a ZIP first.");
        return 0;
    }
    char *path = as ? pick_path(a, PICK_SAVE) : NULL;
    if (as && !path)
        return 0;
    if (as && ze_path_kind(path) == ZE_FILE && choice(a, "Overwrite the selected ZIP?", 0) != 'y') {
        free(path);
        return 0;
    }
    int ok = commit(a) && ze_save(a->zip, as ? path : a->zip->path, a->message, sizeof(a->message));
    if (ok)
        snprintf(a->message, sizeof(a->message), "Saved %s", base_name(a->zip->path));
    free(path);
    return ok;
}
static int can_leave(App *a) {
    if (!dirty(a))
        return 1;
    int c = choice(a, "Save changes to the open ZIP?", 1);
    return c == 'd' || (c == 's' && save_archive(a, 0));
}

static void show_search(App *a, int replace) {
    if (a->focus == BODY && low(&a->doc) < high(&a->doc)) {
        char *s = td_slice(&a->doc, low(&a->doc), high(&a->doc));
        if (s && !strchr(s, '\n'))
            set_field(&a->query, s);
        free(s);
    }
    a->search = replace ? 2 : 1;
    a->focus = FIND;
    a->query.anchor = 0;
    a->query.cursor = a->query.len;
    a->message[0] = 0;
}
static size_t occurrence(const char *text, const char *query, size_t qn, size_t from, size_t to,
                         int back) {
    if (qn > to - from)
        return SIZE_MAX;
    const char *last = NULL, *p = text + from;
    while ((p = strstr(p, query)) != NULL && (size_t)(p - text) <= to - qn) {
        last = p;
        if (!back)
            break;
        p++;
    }
    return last ? (size_t)(last - text) : SIZE_MAX;
}
static int mark_match(App *a, size_t pos, size_t n) {
    a->scroll_text = 0;
    a->doc.anchor = pos;
    a->doc.cursor = pos + n;
    a->goal_col = -1;
    if (a->row >= 0)
        snprintf(a->message, sizeof(a->message), "Match in %s", a->zip->entries[a->row].name);
    return 1;
}
static int find_text(App *a, int back) {
    char *q = td_string(&a->query);
    size_t n = a->query.len;
    if (!n) {
        show_search(a, 0);
        message(a, "Enter text to find.");
        return 0;
    }
    if (!a->zip || a->row < 0) {
        message(a, "Open a ZIP first.");
        return 0;
    }
    char *text = td_string(&a->doc);
    size_t edge = back ? low(&a->doc) : high(&a->doc), pos;
    if (text) {
        pos = occurrence(text, q, n, back ? 0 : edge, back ? edge : a->doc.len, back);
        if (pos != SIZE_MAX)
            return mark_match(a, pos, n);
    }
    if (a->all) {
        size_t index = (size_t)a->row, count = a->zip->count;
        for (size_t i = 1; i < count; i++) {
            index = back ? (index ? index - 1 : count - 1) : (index + 1 == count ? 0 : index + 1);
            if (a->zip->entries[index].directory)
                continue;
            char *other = ze_text(a->zip, index, NULL, 0);
            if (!other)
                continue;
            pos = occurrence(other, q, n, 0, strlen(other), back);
            if (pos != SIZE_MAX) {
                if (!select_entry(a, (int)index, other))
                    return 0;
                return mark_match(a, pos, n);
            }
            free(other);
        }
    }
    if (text) {
        pos = occurrence(text, q, n, 0, a->doc.len, back);
        if (pos != SIZE_MAX)
            return mark_match(a, pos, n);
    }
    message(a, "No matches.");
    return 0;
}
static void replace_one(App *a) {
    if (!a->query.len) {
        show_search(a, 1);
        return;
    }
    char *source = td_string(&a->doc), *q = td_string(&a->query);
    int selected = source && high(&a->doc) - low(&a->doc) == a->query.len &&
                   !memcmp(source + low(&a->doc), q, a->query.len);
    if (!selected && !find_text(a, 0))
        return;
    if (edit_selection(a, &a->doc, td_string(&a->value), a->value.len)) {
        if (!find_text(a, 0))
            message(a, "Replaced one match.");
    }
}
static int replace_document(App *a, const char *value) {
    size_t n = strlen(value), p = a->doc.cursor < n ? a->doc.cursor : n;
    while (p && ((unsigned char)value[p] & 0xc0) == 0x80)
        p--;
    if (!td_edit(&a->doc, 0, a->doc.len, value, n, p)) {
        message(a, "Replacement exceeds 32 MiB or memory is full.");
        return 0;
    }
    a->goal_col = -1;
    return 1;
}
static void replace_all(App *a) {
    if (!a->query.len) {
        show_search(a, 1);
        return;
    }
    if (!a->zip) {
        message(a, "Open a ZIP first.");
        return;
    }
    const char *q = td_string(&a->query), *v = td_string(&a->value);
    if (a->all) {
        ze_edit_plan plan = {0};
        if (!commit(a) ||
            !ze_plan_archive(a->zip, q, v, a->row, &plan, a->message, sizeof(a->message)))
            return;
        if (!plan.active_text || replace_document(a, plan.active_text)) {
            for (size_t i = 0; i < plan.count; i++) {
                StagedEdit *edit = &plan.edits[i];
                ze_install_text(a->zip, edit->index, edit->change);
                edit->change.data = NULL;
            }
            a->doc.committed = a->doc.revision;
            snprintf(a->message, sizeof(a->message),
                     "%zu matches, %zu entries updated, %zu skipped.", plan.counts.matches,
                     plan.count, plan.counts.skipped);
        }
        ze_plan_clear(&plan);
    } else {
        const char *source = td_string(&a->doc);
        size_t count = source ? ze_match_count(source, q, a->query.len) : 0;
        if (!count) {
            message(a, "No matches.");
            return;
        }
        if (!strcmp(q, v)) {
            message(a, "Text is unchanged.");
            return;
        }
        char *out = ze_replace_literal(source, q, v, count);
        if (!out) {
            message(a, "Replacement exceeds 32 MiB or memory is full.");
            return;
        }
        if (replace_document(a, out))
            snprintf(a->message, sizeof(a->message), "%zu replaced.", count);
        free(out);
    }
}
typedef struct {
    App *app;
    int stopped;
} FolderProgress;
static void refresh(App *a) {
    draw(a);
    present(a);
}
static int cancel_folder(void *context) {
    FolderProgress *p = context;
    if (p->stopped || p->app->done)
        return 1;
    term_event e = tio_event(0);
    if (e.key == TK_ESC)
        p->stopped = 1;
    if (e.key == TK_EOF)
        p->app->done = 1;
    if (e.key == TK_RESIZE)
        refresh(p->app);
    return p->stopped || p->app->done;
}
static void folder_action(App *a, int replace) {
    if (!a->query.len) {
        show_search(a, replace);
        message(a, "Enter text to find, then choose a ZIP folder.");
        return;
    }
    char *dir = pick_path(a, PICK_FOLDER);
    if (!dir)
        return;
    FolderProgress progress = {.app = a};
    ze_folder_job job = {.folder = dir,
                         .query = td_string(&a->query),
                         .value = replace ? td_string(&a->value) : NULL,
                         .cancel = cancel_folder,
                         .cancel_data = &progress};
    message(a, "Scanning ZIP folder... Esc cancels.");
    refresh(a);
    ze_preview_folder(&job);
    if (progress.stopped || a->done) {
        message(a, "Folder search cancelled.");
        goto finish;
    }
    char summary[256];
    snprintf(summary, sizeof(summary),
             "%zu matches in %zu entries, %zu ZIPs, %zu skipped, %zu errors%s", job.counts.matches,
             job.counts.files, job.archives, job.counts.skipped, job.failed,
             job.invalid_plan ? ", preview incomplete" : "");
    int apply = replace && job.match_count && !job.invalid_plan;
    message(a, summary);
    if (!report_view(a, replace ? "ZIP folder replacement preview" : "ZIP folder search results",
                     summary, job.results ? job.results : "", apply))
        goto finish;
    ZipMatch *open_match = ze_folder_open_match(&job, a->zip);
    if (open_match && dirty(a)) {
        message(a, "Save the open ZIP, then preview the folder again.");
        goto finish;
    }
    int index = a->row;
    char *path = open_match ? dupstr(a->zip->path) : NULL;
    if (open_match && !path) {
        message(a, "Out of memory.");
        goto finish;
    }
#ifdef _WIN32
    /* The replacement must be able to rename the old file on Windows. */
    if (open_match) {
        ze_close(a->zip);
        a->zip = NULL;
        a->row = -1;
        td_clear(&a->doc);
    }
#endif
    message(a, "Saving matching ZIPs... Esc cancels.");
    refresh(a);
    ze_apply_folder(&job);
    snprintf(summary, sizeof(summary),
             "%zu replacements in %zu entries, %zu ZIPs saved, %zu errors%s", job.counts.matches,
             job.counts.files, job.saved, job.failed, progress.stopped ? ", stopped" : "");
    message(a, summary);
    if (path && (open_match->saved || !a->zip))
        open_archive(a, path, index);
    free(path);
    if (!a->done)
        report_view(a, "ZIP folder replacement results", summary, job.results ? job.results : "",
                    0);
finish:
    ze_folder_clear(&job);
    free(dir);
}
static const char help_text[] =
    "Open and save\n"
    "  Ctrl+O opens a ZIP. Ctrl+S saves all changed entries.\n"
    "  F2 / Ctrl+Shift+S saves a copy. Ctrl+Q closes zedit.\n"
    "  In the path chooser, type a path or use Tab and the arrows.\n"
    "  Enter opens a directory or file. F2 chooses the displayed folder.\n\n"
    "Entry list and editor\n"
    "  F5 / Shift+Tab switches panes. Click an entry to read it.\n"
    "  Arrows, Home, End and Page Up/Down navigate the list or text.\n"
    "  Ctrl+Left/Right moves by word. Ctrl+Home/End moves to a document edge.\n"
    "  Shift+arrows or mouse drag selects. Ctrl+A selects all.\n"
    "  Ctrl+C/X/V copies, cuts and pastes. Terminal Paste also works.\n"
    "  Ctrl+Z undoes, Ctrl+Y redoes, Ctrl+D duplicates a line.\n"
    "  Text is UTF-8. Changes to all visited entries are kept until Save.\n\n"
    "Search and replace (literal, case-sensitive)\n"
    "  Ctrl+F opens Find. Ctrl+H / F4 opens Replace. Esc closes the bar.\n"
    "  Tab switches fields. F6 switches current entry / all ZIP entries.\n"
    "  Enter in Find, F3 or Ctrl+G finds the next match.\n"
    "  Shift+F3 / F11 finds the previous match.\n"
    "  Enter in Replace or F7 replaces one match. F8 replaces all.\n"
    "  F9 searches a folder of ZIPs, including its subfolders.\n"
    "  F10 previews replacement. Y confirms writing the matching ZIPs.\n";
static void action(App *a, int command) {
    switch (command) {
    case OPEN: {
        char *path = pick_path(a, PICK_OPEN);
        if (path && can_leave(a))
            open_archive(a, path, -1);
        free(path);
        break;
    }
    case SAVE:
        save_archive(a, 0);
        break;
    case SAVE_AS:
        save_archive(a, 1);
        break;
    case QUIT:
        if (can_leave(a))
            a->done = 1;
        break;
    case CLOSE_SEARCH:
        a->search = 0;
        a->focus = a->doc.data ? BODY : LIST;
        break;
    case HELP:
        report_view(a, "zedit terminal help", "Keyboard and mouse controls", help_text, 0);
        break;
    case SEARCH:
    case SUBST:
        show_search(a, command == SUBST);
        break;
    case PREVIOUS:
    case NEXT:
        find_text(a, command == PREVIOUS);
        break;
    case SCOPE:
        a->all = !a->all;
        if (!a->search)
            show_search(a, 0);
        break;
    case REPLACE_ONE:
        replace_one(a);
        break;
    case REPLACE_ALL:
        replace_all(a);
        break;
    case FOLDER_FIND:
    case FOLDER_REPLACE:
        folder_action(a, command == FOLDER_REPLACE);
        break;
    }
}

static void list_key(App *a, term_event e) {
    if (!a->zip || !a->zip->count)
        return;
    if (e.key == TK_ENTER || e.key == TK_TAB || e.key == TK_RIGHT) {
        if (a->doc.data)
            a->focus = BODY;
        return;
    }
    size_t i = (size_t)a->row, last = a->zip->count - 1,
           step = a->height > 0 ? (size_t)a->height : 1;
    switch (e.key) {
    case TK_UP:
        if (i)
            i--;
        break;
    case TK_DOWN:
        if (i < last)
            i++;
        break;
    case TK_HOME:
        i = 0;
        break;
    case TK_END:
        i = last;
        break;
    case TK_PGUP:
        i = step > i ? 0 : i - step;
        break;
    case TK_PGDN:
        i = last - i < step ? last : i + step;
        break;
    case TK_TEXT:
        for (size_t n = 0; n < a->zip->count; n++) {
            i = i < last ? i + 1 : 0;
            if (!strncmp(a->zip->entries[i].name, e.text, e.len))
                break;
        }
        break;
    default:
        return;
    }
    a->scroll_list = 0;
    if ((int)i != a->row)
        select_entry(a, (int)i, NULL);
}
static void handle_mouse(App *a, term_event e) {
    if (e.mouse == M_UP) {
        a->drag = 0;
        return;
    }
    if (e.y < 0 || e.x < 0 || a->height < 1 || a->cols < 36)
        return;
    int cmd = clicked(a, e);
    if (cmd >= 0) {
        action(a, cmd);
        return;
    }
    if (a->search && e.mouse == M_DOWN && (e.y == 1 || (a->search == 2 && e.y == 2))) {
        int is_find = e.y == 1;
        a->focus = is_find ? FIND : REPLACE;
        term_doc *d = is_find ? &a->query : &a->value;
        int x = e.x - (is_find ? 6 : 9);
        move_to(d, td_at_column(d, 0, d->left + (size_t)(x > 0 ? x : 0)), e.mods & TM_SHIFT);
        return;
    }
    if (e.y < a->first || e.y >= a->first + a->height)
        return;
    int delta = e.mouse == M_WHEEL_UP ? -3 : e.mouse == M_WHEEL_DOWN ? 3 : 0;
    if (e.x < a->split && !a->drag) {
        if (!a->zip)
            return;
        if (delta) {
            int max = (int)a->zip->count - a->height;
            if (max < 0)
                max = 0;
            if (delta < 0)
                a->list_top = a->list_top > 3 ? a->list_top - 3 : 0;
            else
                a->list_top = max - a->list_top > 3 ? a->list_top + 3 : max;
            a->scroll_list = 1;
        } else if (e.mouse == M_DOWN) {
            size_t i = (size_t)a->list_top + (size_t)(e.y - a->first);
            if (i < a->zip->count) {
                if ((int)i != a->row)
                    select_entry(a, (int)i, NULL);
                a->focus = LIST;
            }
        }
    } else if (a->doc.data) {
        term_doc *d = &a->doc;
        if (delta) {
            d->top = td_line(d, d->top, delta);
            a->scroll_text = 1;
            return;
        }
        if (e.mouse != M_DOWN && !(a->drag && e.mouse == M_DRAG))
            return;
        size_t line = td_line(d, d->top, e.y - a->first);
        int x = e.x - a->split - 1;
        size_t p = td_at_column(d, line, d->left + (size_t)(x > 0 ? x : 0));
        a->focus = BODY;
        a->goal_col = -1;
        a->scroll_text = 0;
        move_to(d, p, e.mouse == M_DRAG || (e.mods & TM_SHIFT));
        a->drag = 1;
    }
}
static int open_pasted_path(App *a, const char *text, size_t n) {
    if (!n || n > 32768 || memchr(text, 0, n))
        return 0;
    while (n && isspace((unsigned char)text[n - 1]))
        n--;
    if (n >= 2 && (*text == '\'' || *text == '"') && text[n - 1] == *text) {
        text++;
        n -= 2;
    }
    int uri = n >= 7 && !memcmp(text, "file://", 7);
    if (uri) {
        text += 7;
        n -= 7;
        if (n >= 10 && !memcmp(text, "localhost/", 10)) {
            text += 9;
            n -= 9;
        }
    }
    char *path = malloc(n + 1);
    if (!path)
        return 0;
    size_t used = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)text[i];
        if (uri && c == '%' && i + 2 < n && isxdigit((unsigned char)text[i + 1]) &&
            isxdigit((unsigned char)text[i + 2])) {
            char byte[] = {text[i + 1], text[i + 2], 0};
            c = (int)strtol(byte, NULL, 16);
            i += 2;
        }
#ifndef _WIN32
        else if (!uri && c == '\\' && i + 1 < n && text[i + 1] == ' ') {
            c = ' ';
            i++;
        }
#endif
        if (!c) {
            free(path);
            return 0;
        }
        path[used++] = (char)c;
    }
    path[used] = 0;
#ifdef _WIN32
    if (uri && used > 3 && path[0] == '/' && path[2] == ':')
        memmove(path, path + 1, used);
#endif
    int found = ze_zip_name(path) && ze_path_kind(path) == ZE_FILE;
    if (found && can_leave(a))
        open_archive(a, path, -1);
    free(path);
    return found;
}
static void handle(App *a, term_event e) {
    int command = -1;
    switch (e.key) {
    case TK_NONE:
    case TK_RESIZE:
        return;
    case TK_EOF:
        a->done = 1;
        return;
    case TK_INVALID:
        message(a, "Input exceeds the text limit or contains invalid text.");
        return;
    case TK_MOUSE:
        handle_mouse(a, e);
        return;
    case 17:
        command = QUIT;
        break;
    case 15:
        command = OPEN;
        break;
    case 19:
        command = (e.mods & TM_SHIFT) ? SAVE_AS : SAVE;
        break;
    case TK_F1:
        command = HELP;
        break;
    case TK_F2:
        command = SAVE_AS;
        break;
    case 6:
        command = SEARCH;
        break;
    case 8:
    case TK_F4:
        command = SUBST;
        break;
    case TK_F3:
    case 7:
        command = (e.mods & TM_SHIFT) ? PREVIOUS : NEXT;
        break;
    case TK_F11:
        command = PREVIOUS;
        break;
    case TK_F6:
        command = SCOPE;
        break;
    case TK_F7:
        command = REPLACE_ONE;
        break;
    case TK_F8:
        command = REPLACE_ALL;
        break;
    case TK_F9:
        command = FOLDER_FIND;
        break;
    case TK_F10:
        command = FOLDER_REPLACE;
        break;
    case TK_ESC:
        if (a->search)
            command = CLOSE_SEARCH;
        break;
    }
    if (command >= 0) {
        action(a, command);
        return;
    }
    if (e.key == TK_F5 || (e.key == TK_TAB && (e.mods & TM_SHIFT))) {
        a->focus = a->focus == LIST && a->doc.data ? BODY : LIST;
        return;
    }
    if (a->focus == LIST && (e.key == TK_PASTE || e.key == TK_TEXT) &&
        open_pasted_path(a, e.text, e.len))
        return;
    if (a->focus == FIND || a->focus == REPLACE) {
        if (e.key == TK_TAB) {
            a->focus =
                a->search == 2 ? (a->focus == FIND ? REPLACE : FIND) : (a->doc.data ? BODY : LIST);
            return;
        }
        if (e.key == TK_ENTER) {
            action(a, a->focus == FIND ? NEXT : REPLACE_ONE);
            return;
        }
        document_key(a, a->focus == FIND ? &a->query : &a->value, e, 1);
    } else if (a->focus == LIST)
        list_key(a, e);
    else if (a->doc.data) {
        a->scroll_text = 0;
        document_key(a, &a->doc, e, 0);
    }
}
static int run_terminal(const char *path) {
    App a = {.row = -1, .goal_col = -1, .focus = LIST};
    if (!set_field(&a.query, "") || !set_field(&a.value, "")) {
        td_clear(&a.query);
        td_clear(&a.value);
        fputs("zedit: out of memory.\n", stderr);
        return 1;
    }
    if (!tio_start()) {
        td_clear(&a.query);
        td_clear(&a.value);
        fputs("zedit: --terminal requires an interactive terminal for input and output.\n", stderr);
        return 2;
    }
    if (path)
        open_archive(&a, path, -1);
    while (!a.done) {
        refresh(&a);
        if (a.done)
            break;
        term_event e;
        do {
            e = tio_event(-1);
        } while (e.key == TK_NONE);
        handle(&a, e);
    }
    tio_stop();
    ze_close(a.zip);
    td_clear(&a.doc);
    td_clear(&a.query);
    td_clear(&a.value);
    tb_free(&a.frame);
    free(a.clipboard);
    return 0;
}
int ze_terminal_dispatch(int argc, char **argv) {
    int requested = 0;
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++)
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--terminal")) {
            requested = 1;
            break;
        }
    if (!requested)
        return -1;
    const char *path = NULL;
    int options = 1;
    for (int i = 1; i < argc; i++) {
        if (options && !strcmp(argv[i], "--")) {
            options = 0;
            continue;
        }
        if (options && (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--terminal")))
            continue;
        if (path || (options && argv[i][0] == '-')) {
            fputs("Usage: zedit -t | --terminal [--] [archive.zip]\n", stderr);
            return 2;
        }
        path = argv[i];
    }
    return run_terminal(path);
}
#ifdef _WIN32
int ze_terminal_dispatch_windows(void) {
    int argc = 0;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wide)
        return -1;
    int requested = 0;
    for (int i = 1; i < argc && wcscmp(wide[i], L"--"); i++)
        if (!wcscmp(wide[i], L"-t") || !wcscmp(wide[i], L"--terminal")) {
            requested = 1;
            break;
        }
    if (!requested) {
        LocalFree(wide);
        return -1;
    }
    char **argv = calloc((size_t)argc, sizeof(*argv));
    int status = 1;
    if (argv) {
        int i = 0;
        for (; i < argc; i++) {
            int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1, NULL, 0, NULL,
                                        NULL);
            if (!n || !(argv[i] = malloc((size_t)n)))
                break;
            WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL);
        }
        if (i == argc)
            status = ze_terminal_dispatch(argc, argv);
        for (int k = 0; k < i; k++)
            free(argv[k]);
        free(argv);
    }
    LocalFree(wide);
    return status;
}
#endif
