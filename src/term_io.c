#define _POSIX_C_SOURCE 200809L
#include "term_io.h"
#include "zip.h"
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

int tb_append(tbuf *b, const char *s, size_t n) {
    if (b->failed || n >= SIZE_MAX - b->len) {
        b->failed = 1;
        return 0;
    }
    size_t need = b->len + n + 1;
    if (b->cap < need) {
        size_t cap = b->cap > 128 ? b->cap : 128;
        while (cap < need && cap <= SIZE_MAX / 2)
            cap *= 2;
        if (cap < need)
            cap = need;
        char *p = realloc(b->data, cap);
        if (!p) {
            b->failed = 1;
            return 0;
        }
        b->data = p;
        b->cap = cap;
    }
    if (n)
        memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
    return 1;
}
void tb_put(tbuf *b, const char *s) { tb_append(b, s, strlen(s)); }
void tb_fmt(tbuf *b, const char *fmt, ...) {
    char local[192];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(local, sizeof(local), fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(local)) {
        b->failed = 1;
        return;
    }
    tb_append(b, local, (size_t)n);
}
void tb_reset(tbuf *b) {
    b->len = 0;
    b->failed = 0;
    if (b->data)
        b->data[0] = 0;
}
void tb_free(tbuf *b) {
    free(b->data);
    *b = (tbuf){0};
}

static int active;
static tbuf input_text;
#ifdef _WIN32
static HANDLE input, output;
static DWORD original_input, original_output;
static UINT original_cp;
#else
static struct termios original;
static int signal_pipe[2] = {-1, -1};
static const int signals[] = {SIGWINCH, SIGHUP, SIGTERM, SIGINT, SIGQUIT};
static struct sigaction old_handlers[sizeof(signals) / sizeof(signals[0])];
static volatile sig_atomic_t quitting, resized;
static void wake(int sig) {
    int saved = errno;
    if (sig == SIGWINCH)
        resized = 1;
    else
        quitting = 1;
    char c = 1;
    ssize_t written = write(signal_pipe[1], &c, 1);
    (void)written; /* A full pipe already wakes poll. */
    errno = saved;
}
#endif

int tio_write(const char *s, size_t n) {
    while (n) {
#ifdef _WIN32
        DWORD wrote;
        DWORD chunk = n > 65536 ? 65536 : (DWORD)n;
        if (!WriteFile(output, s, chunk, &wrote, NULL) || !wrote)
            return 0;
#else
        ssize_t wrote = write(STDOUT_FILENO, s, n);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return 0;
#endif
        s += wrote;
        n -= (size_t)wrote;
    }
    return 1;
}
static void control(const char *s) { tio_write(s, strlen(s)); }
int tio_start(void) {
#ifdef _WIN32
    input = GetStdHandle(STD_INPUT_HANDLE);
    output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!GetConsoleMode(input, &original_input) || !GetConsoleMode(output, &original_output)) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED)
            return 0;
        input = GetStdHandle(STD_INPUT_HANDLE);
        output = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!GetConsoleMode(input, &original_input) || !GetConsoleMode(output, &original_output))
            return 0;
    }
    if (!SetConsoleMode(output, original_output | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
                                    ENABLE_PROCESSED_OUTPUT))
        return 0;
    if (!SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT)) {
        SetConsoleMode(output, original_output);
        return 0;
    }
    original_cp = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
#else
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &original))
        return 0;
    const char *term = getenv("TERM");
    if (term && !strcmp(term, "dumb"))
        return 0;
    if (pipe(signal_pipe))
        return 0;
    for (int i = 0; i < 2; i++) {
        if (fcntl(signal_pipe[i], F_SETFL, O_NONBLOCK) ||
            fcntl(signal_pipe[i], F_SETFD, FD_CLOEXEC)) {
            close(signal_pipe[0]);
            close(signal_pipe[1]);
            return 0;
        }
    }
    struct termios raw = original;
    raw.c_iflag &= ~(IXON | ICRNL | INLCR | IGNCR | ISTRIP | BRKINT | PARMRK);
    raw.c_lflag &= ~(ECHO | ECHONL | ICANON | IEXTEN | ISIG);
    raw.c_oflag &= ~OPOST;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw)) {
        close(signal_pipe[0]);
        close(signal_pipe[1]);
        return 0;
    }
    struct sigaction sa = {0};
    sa.sa_handler = wake;
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        sigaction(signals[i], &sa, &old_handlers[i]);
    setlocale(LC_CTYPE, "");
#endif
    active = 1;
    atexit(tio_stop);
    control("\033[?1049h\033[?7l\033[?2004h\033[?1002h\033[?1006h\033[2J\033[H");
    return 1;
}
void tio_stop(void) {
    if (!active)
        return;
    active = 0;
    control("\033[0m\033[?1006l\033[?1002l\033[?2004l\033[?25h\033[?7h\033[?1049l");
#ifdef _WIN32
    SetConsoleOutputCP(original_cp);
    SetConsoleMode(input, original_input);
    SetConsoleMode(output, original_output);
#else
    tcsetattr(STDIN_FILENO, TCSANOW, &original);
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        sigaction(signals[i], &old_handlers[i], NULL);
    close(signal_pipe[0]);
    close(signal_pipe[1]);
#endif
    tb_free(&input_text);
}
void tio_size(int *cols, int *rows) {
    *cols = 80;
    *rows = 24;
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(output, &info)) {
        *cols = info.srWindow.Right - info.srWindow.Left + 1;
        *rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    }
#else
    struct winsize size;
    if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) && size.ws_col && size.ws_row) {
        *cols = size.ws_col;
        *rows = size.ws_row;
    }
#endif
}
static term_event key(int k) { return (term_event){.key = k}; }
#ifdef _WIN32
term_event tio_event(int timeout) {
    static wchar_t surrogate;
    static DWORD previous_buttons;
    static term_event last;
    static WORD repeat;
    if (repeat) {
        repeat--;
        return last;
    }
    if (WaitForSingleObject(input, timeout < 0 ? INFINITE : (DWORD)timeout) != WAIT_OBJECT_0)
        return key(TK_NONE);
    INPUT_RECORD r;
    DWORD n;
    if (!ReadConsoleInputW(input, &r, 1, &n) || !n)
        return key(TK_EOF);
    if (r.EventType == WINDOW_BUFFER_SIZE_EVENT)
        return key(TK_RESIZE);
    if (r.EventType == MOUSE_EVENT) {
        MOUSE_EVENT_RECORD m = r.Event.MouseEvent;
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (!GetConsoleScreenBufferInfo(output, &info))
            return key(TK_NONE);
        int action;
        if (m.dwEventFlags == MOUSE_WHEELED)
            action = (SHORT)HIWORD(m.dwButtonState) > 0 ? M_WHEEL_UP : M_WHEEL_DOWN;
        else if (m.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED)
            action = m.dwEventFlags == MOUSE_MOVED ? M_DRAG : M_DOWN;
        else if (previous_buttons & FROM_LEFT_1ST_BUTTON_PRESSED)
            action = M_UP;
        else
            return key(TK_NONE);
        previous_buttons = m.dwButtonState;
        return (term_event){.key = TK_MOUSE,
                            .mouse = action,
                            .x = m.dwMousePosition.X - info.srWindow.Left,
                            .y = m.dwMousePosition.Y - info.srWindow.Top,
                            .mods = (m.dwControlKeyState & SHIFT_PRESSED) ? TM_SHIFT : 0};
    }
    if (r.EventType != KEY_EVENT || !r.Event.KeyEvent.bKeyDown)
        return key(TK_NONE);
    KEY_EVENT_RECORD k = r.Event.KeyEvent;
    DWORD state = k.dwControlKeyState;
    int mods = (state & SHIFT_PRESSED ? TM_SHIFT : 0) |
               (state & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED) ? TM_CTRL : 0) |
               (state & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED) ? TM_ALT : 0);
    int code = TK_NONE;
    switch (k.wVirtualKeyCode) {
    case VK_LEFT:
        code = TK_LEFT;
        break;
    case VK_RIGHT:
        code = TK_RIGHT;
        break;
    case VK_UP:
        code = TK_UP;
        break;
    case VK_DOWN:
        code = TK_DOWN;
        break;
    case VK_HOME:
        code = TK_HOME;
        break;
    case VK_END:
        code = TK_END;
        break;
    case VK_PRIOR:
        code = TK_PGUP;
        break;
    case VK_NEXT:
        code = TK_PGDN;
        break;
    case VK_DELETE:
        code = TK_DELETE;
        break;
    case VK_ESCAPE:
        code = TK_ESC;
        break;
    case VK_TAB:
        code = TK_TAB;
        break;
    case VK_RETURN:
        code = TK_ENTER;
        break;
    case VK_BACK:
        code = TK_BACKSPACE;
        break;
    default:
        if (k.wVirtualKeyCode >= VK_F1 && k.wVirtualKeyCode <= VK_F12)
            code = TK_F1 + k.wVirtualKeyCode - VK_F1;
        else if ((mods & TM_CTRL) && !(mods & TM_ALT) && k.wVirtualKeyCode >= 'A' &&
                 k.wVirtualKeyCode <= 'Z')
            code = k.wVirtualKeyCode - 'A' + 1;
        break;
    }
    last = (term_event){.key = code, .mods = mods};
    if (code == TK_NONE && k.uChar.UnicodeChar >= 32) {
        wchar_t u = k.uChar.UnicodeChar, chars[2];
        int count = 1;
        if (u >= 0xd800 && u <= 0xdbff) {
            surrogate = u;
            return key(TK_NONE);
        }
        if (surrogate && u >= 0xdc00 && u <= 0xdfff) {
            chars[0] = surrogate;
            chars[1] = u;
            count = 2;
        } else
            chars[0] = u;
        surrogate = 0;
        static char bytes[8];
        int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chars, count, bytes,
                                      sizeof(bytes) - 1, NULL, NULL);
        if (len) {
            bytes[len] = 0;
            last = (term_event){.key = TK_TEXT, .text = bytes, .len = (size_t)len};
        }
    }
    repeat = k.wRepeatCount ? k.wRepeatCount - 1 : 0;
    return last;
}
#else
enum { IN_TIMEOUT = -1, IN_EOF = -2, IN_RESIZE = -3 };
static unsigned char pending[8192];
static size_t pos, end;
static int next_byte(int timeout) {
    for (;;) {
        if (quitting)
            return IN_EOF;
        if (resized) {
            resized = 0;
            return IN_RESIZE;
        }
        if (pos < end)
            return pending[pos++];
        struct pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {signal_pipe[0], POLLIN, 0}};
        int rc = poll(fds, 2, timeout);
        if (rc < 0 && errno == EINTR)
            continue;
        if (!rc)
            return IN_TIMEOUT;
        if (rc < 0)
            return IN_EOF;
        if (fds[1].revents) {
            char bytes[64];
            while (read(signal_pipe[0], bytes, sizeof(bytes)) > 0) {
            }
            continue;
        }
        ssize_t got = read(STDIN_FILENO, pending, sizeof(pending));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return IN_EOF;
        pos = 0;
        end = (size_t)got;
    }
}
static term_event paste(void) {
    static const char marker[] = "\033[201~";
    size_t matched = 0;
    int bad = 0;
    tb_reset(&input_text);
    for (;;) {
        int c = next_byte(-1);
        if (c == IN_RESIZE)
            continue;
        if (c < 0)
            return key(TK_EOF);
        if (c == marker[matched]) {
            if (++matched == sizeof(marker) - 1)
                break;
            continue;
        }
        if (matched && !bad)
            tb_append(&input_text, marker, matched);
        matched = 0;
        if (c == marker[0]) {
            matched = 1;
            continue;
        }
        char byte = (char)c;
        if (input_text.len >= ZE_TEXT_LIMIT || !c || input_text.failed)
            bad = 1;
        if (!bad)
            tb_append(&input_text, &byte, 1);
    }
    if (bad || input_text.failed)
        return key(TK_INVALID);
    return (term_event){
        .key = TK_PASTE, .text = input_text.data ? input_text.data : "", .len = input_text.len};
}
static term_event sequence(int leader) {
    char seq[64];
    size_t n = 0;
    for (;;) {
        int c = next_byte(80);
        if (c == IN_RESIZE)
            continue;
        if (c == IN_EOF)
            return key(TK_EOF);
        if (c < 0 || n == sizeof(seq) - 1)
            return key(TK_NONE);
        seq[n++] = (char)c;
        if (c >= 0x40 && c <= 0x7e)
            break;
    }
    char final = seq[--n];
    seq[n] = 0;
    if (seq[0] == '<' && (final == 'M' || final == 'm')) {
        int b, x, y;
        if (sscanf(seq + 1, "%5d;%6d;%6d", &b, &x, &y) != 3 || x < 1 || y < 1)
            return key(TK_NONE);
        int action;
        if (b & 64)
            action = (b & 1) ? M_WHEEL_DOWN : M_WHEEL_UP;
        else if ((b & 3) != 0)
            return key(TK_NONE);
        else
            action = final == 'm' ? M_UP : (b & 32) ? M_DRAG : M_DOWN;
        return (term_event){.key = TK_MOUSE,
                            .mods = (b & 4) ? TM_SHIFT : 0,
                            .mouse = action,
                            .x = x - 1,
                            .y = y - 1};
    }
    int first = 0, modifier = 1, third = 0;
    sscanf(seq, "%6d;%3d;%6d", &first, &modifier, &third);
    int mods = modifier > 0 ? (modifier - 1) & 7 : 0, k = TK_NONE;
    switch (final) {
    case 'A':
        k = TK_UP;
        break;
    case 'B':
        k = TK_DOWN;
        break;
    case 'C':
        k = TK_RIGHT;
        break;
    case 'D':
        k = TK_LEFT;
        break;
    case 'H':
        k = TK_HOME;
        break;
    case 'F':
        k = TK_END;
        break;
    case 'Z':
        k = TK_TAB;
        mods |= TM_SHIFT;
        break;
    case 'P':
    case 'Q':
    case 'R':
    case 'S':
        k = TK_F1 + final - 'P';
        break;
    case 'u':
        if ((mods & TM_CTRL) && first >= 65 && first <= 122)
            k = (first & 31);
        break;
    case '~':
        switch (first) {
        case 1:
        case 7:
            k = TK_HOME;
            break;
        case 4:
        case 8:
            k = TK_END;
            break;
        case 3:
            k = TK_DELETE;
            break;
        case 5:
            k = TK_PGUP;
            break;
        case 6:
            k = TK_PGDN;
            break;
        case 11:
        case 12:
        case 13:
        case 14:
        case 15:
            k = TK_F1 + first - 11;
            break;
        case 17:
        case 18:
        case 19:
        case 20:
        case 21:
            k = TK_F6 + first - 17;
            break;
        case 23:
            k = TK_F11;
            break;
        case 24:
            k = TK_F12;
            break;
        case 27:
            if ((mods & TM_CTRL) && third >= 65 && third <= 122)
                k = (third & 31);
            break;
        case 200:
            return paste();
        }
        break;
    }
    (void)leader;
    return (term_event){.key = k, .mods = mods};
}
term_event tio_event(int timeout) {
    int c = next_byte(timeout);
    if (c == IN_TIMEOUT)
        return key(TK_NONE);
    if (c == IN_RESIZE)
        return key(TK_RESIZE);
    if (c == IN_EOF)
        return key(TK_EOF);
    if (c == 27) {
        c = next_byte(35);
        if (c == '[' || c == 'O')
            return sequence(c);
        if (c >= 0 && pos)
            pos--;
        return key(TK_ESC);
    }
    if (c == 127 || (c == 8 && original.c_cc[VERASE] == 8))
        return key(TK_BACKSPACE);
    if (c == '\r' || c == '\n')
        return key(TK_ENTER);
    if (c == '\t')
        return key(TK_TAB);
    if (c < 32)
        return key(c);
    tb_reset(&input_text);
    for (;;) {
        char bytes[4] = {(char)c};
        size_t n = c < 128 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        for (size_t i = 1; i < n; i++) {
            int b;
            do {
                b = next_byte(250);
            } while (b == IN_RESIZE);
            if (b < 0 || (b & 0xc0) != 0x80) {
                if (b >= 0 && pos)
                    pos--;
                return key(TK_INVALID);
            }
            bytes[i] = (char)b;
        }
        if (!tb_append(&input_text, bytes, n))
            return key(TK_INVALID);
        if (pos == end || pending[pos] < 32 || pending[pos] == 127)
            break;
        c = pending[pos++];
    }
    return (term_event){.key = TK_TEXT, .text = input_text.data, .len = input_text.len};
}
#endif

#ifdef _WIN32
void tio_copy(const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (!n)
        return;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * sizeof(wchar_t));
    wchar_t *p = mem ? GlobalLock(mem) : NULL;
    if (!p) {
        if (mem)
            GlobalFree(mem);
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, text, -1, p, n);
    GlobalUnlock(mem);
    if (OpenClipboard(GetConsoleWindow())) {
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem))
            mem = NULL;
        CloseClipboard();
    }
    if (mem)
        GlobalFree(mem);
}
char *tio_clipboard(void) {
    if (!OpenClipboard(GetConsoleWindow()))
        return NULL;
    HANDLE mem = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *p = mem ? GlobalLock(mem) : NULL;
    char *out = NULL;
    if (p) {
        int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, NULL, 0, NULL, NULL);
        if (n > 0 && (size_t)n <= ZE_TEXT_LIMIT + 1 && (out = malloc((size_t)n)))
            WideCharToMultiByte(CP_UTF8, 0, p, -1, out, n, NULL, NULL);
        GlobalUnlock(mem);
    }
    CloseClipboard();
    return out;
}
#else
static const char *clip_command(int reading) {
#ifdef __APPLE__
    return reading ? "pbpaste 2>/dev/null" : "pbcopy >/dev/null 2>&1";
#else
    if (getenv("WAYLAND_DISPLAY"))
        return reading ? "wl-paste --no-newline 2>/dev/null" : "wl-copy >/dev/null 2>&1";
    if (getenv("DISPLAY"))
        return reading ? "xclip -selection clipboard -out 2>/dev/null"
                       : "xclip -selection clipboard -in >/dev/null 2>&1";
    return NULL;
#endif
}
void tio_copy(const char *text) {
    size_t n = strlen(text);
    const char *cmd = clip_command(0);
    if (cmd) {
        FILE *f = popen(cmd, "w");
        if (f) {
            struct sigaction ignore = {0}, old;
            ignore.sa_handler = SIG_IGN;
            sigemptyset(&ignore.sa_mask);
            sigaction(SIGPIPE, &ignore, &old);
            int ok = fwrite(text, 1, n, f) == n;
            int status = pclose(f);
            sigaction(SIGPIPE, &old, NULL);
            if (ok && !status)
                return;
        }
    }
    /* OSC 52 forwards explicit Copy to supporting terminals, including over SSH. */
    if (n > 100000)
        return;
    const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    tbuf out = {0};
    tb_put(&out, "\033]52;c;");
    for (size_t i = 0; i < n; i += 3) {
        size_t rest = n - i;
        unsigned v = (unsigned char)text[i] << 16;
        if (rest > 1)
            v |= (unsigned char)text[i + 1] << 8;
        if (rest > 2)
            v |= (unsigned char)text[i + 2];
        char group[] = {alphabet[v >> 18], alphabet[(v >> 12) & 63],
                        rest > 1 ? alphabet[(v >> 6) & 63] : '=',
                        rest > 2 ? alphabet[v & 63] : '='};
        tb_append(&out, group, 4);
    }
    tb_put(&out, "\a");
    if (!out.failed)
        tio_write(out.data, out.len);
    tb_free(&out);
}
char *tio_clipboard(void) {
    const char *cmd = clip_command(1);
    if (!cmd)
        return NULL;
    FILE *f = popen(cmd, "r");
    if (!f)
        return NULL;
    tbuf out = {0};
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f))) {
        if (out.len + n > ZE_TEXT_LIMIT || memchr(chunk, 0, n) || !tb_append(&out, chunk, n)) {
            out.failed = 1;
            break;
        }
    }
    int ok = !ferror(f) && !out.failed;
    if (pclose(f) || !ok) {
        tb_free(&out);
        return NULL;
    }
    if (!out.data)
        tb_append(&out, "", 0);
    return out.data;
}
#endif
