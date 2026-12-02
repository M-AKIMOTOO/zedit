#ifndef ZEDIT_TERM_IO_H
#define ZEDIT_TERM_IO_H
#include <stddef.h>

typedef struct {
    char *data;
    size_t len, cap;
    int failed;
} tbuf;
int tb_append(tbuf *b, const char *s, size_t n);
void tb_put(tbuf *b, const char *s);
void tb_fmt(tbuf *b, const char *fmt, ...);
void tb_reset(tbuf *b);
void tb_free(tbuf *b);
enum {
    TK_NONE = 256,
    TK_TEXT,
    TK_PASTE,
    TK_LEFT,
    TK_RIGHT,
    TK_UP,
    TK_DOWN,
    TK_HOME,
    TK_END,
    TK_PGUP,
    TK_PGDN,
    TK_DELETE,
    TK_BACKSPACE,
    TK_TAB,
    TK_ENTER,
    TK_ESC,
    TK_MOUSE,
    TK_F1,
    TK_F2,
    TK_F3,
    TK_F4,
    TK_F5,
    TK_F6,
    TK_F7,
    TK_F8,
    TK_F9,
    TK_F10,
    TK_F11,
    TK_F12,
    TK_RESIZE,
    TK_EOF,
    TK_INVALID
};
enum { TM_SHIFT = 1, TM_ALT = 2, TM_CTRL = 4 };
enum { M_DOWN, M_DRAG, M_UP, M_WHEEL_UP, M_WHEEL_DOWN };
typedef struct {
    int key, mods, mouse, x, y;
    const char *text;
    size_t len;
} term_event;
int tio_start(void);
void tio_stop(void);
void tio_size(int *cols, int *rows);
int tio_write(const char *bytes, size_t n);
term_event tio_event(int timeout_ms);
void tio_copy(const char *text);
char *tio_clipboard(void);
#endif
