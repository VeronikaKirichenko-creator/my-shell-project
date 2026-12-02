#include "common.h"
#include "lineedit.h"
#include "jobs.h"
#include "memory.h"
#include "signals.h"
#include "state.h"
#include <errno.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

// коды управляющих клавиш
#define KEY_CTRL_C    0x03
#define KEY_CTRL_D    0x04
#define KEY_CTRL_H    0x08 // Backspace 
#define KEY_ESC       0x1b // начало escape-последовательности (стрелки и т.п.)
#define KEY_BACKSPACE 0x7f
#define KEY_PRINTABLE 0x20 // коды меньше - управляющие символы
#define ESC_SEQ_MAX   8    // длиннее последовательностей xterm не бывает

typedef struct {
    const char* prompt;
    Buf line;
    size_t pos;
} Editor;

typedef enum { READ_OK,
               READ_EOF,
               READ_INTR,
               READ_FAIL } ReadResult;

static void out(const char* s, size_t n) {
    (void)write_all(STDERR_FILENO, s, n);
}

static void out_str(const char* s) {
    out(s, strlen(s));
}

static int set_mode(const struct termios* mode) {
    int rc;
    do {
        rc = tcsetattr(STDIN_FILENO, TCSADRAIN, mode);
    } while(rc < 0 && errno == EINTR);
    return rc;
}

static bool raw_on(struct termios* saved) {
    if(tcgetattr(STDIN_FILENO, saved) < 0) return false;
    struct termios raw = *saved;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)IXON;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    return set_mode(&raw) == 0;
}

static ReadResult read_byte(unsigned char* c) {
    for(;;) {
        WaitResult w = signals_wait_input(STDIN_FILENO, true);
        if(w == WAIT_INTERRUPT) return READ_INTR;
        if(w == WAIT_CHILD) {
            jobs_update();
            continue;
        }
        ssize_t n = read(STDIN_FILENO, c, 1);
        if(n == 1) return READ_OK;
        if(n == 0) return READ_EOF;
        if(errno != EINTR) return READ_FAIL;
    }
}

static void refresh(Editor* e) {
    Buf b;
    buf_init(&b);
    buf_add_char(&b, '\r');
    buf_add_str(&b, e->prompt);
    buf_add_mem(&b, e->line.data ? e->line.data : "", e->line.len);
    buf_add_str(&b, "\x1b[K");
    if(e->pos < e->line.len) buf_printf(&b, "\x1b[%zuD", e->line.len - e->pos);
    out(b.data, b.len);
    buf_free(&b);
}

static void insert_char(Editor* e, char c) {
    if(e->pos == e->line.len) {
        buf_add_char(&e->line, c);
        e->pos++;
        out(&c, 1);
        return;
    }
    buf_add_char(&e->line, '\0');
    memmove(e->line.data + e->pos + 1, e->line.data + e->pos, e->line.len - e->pos - 1);
    e->line.data[e->pos] = c;
    e->pos++;
    refresh(e);
}

static void delete_at(Editor* e, size_t at) {
    memmove(e->line.data + at, e->line.data + at + 1, e->line.len - at - 1);
    e->line.len--;
    e->line.data[e->line.len] = '\0';
}

static void backspace(Editor* e) {
    if(e->pos == 0) return;
    if(e->pos == e->line.len) {
        delete_at(e, e->pos - 1);
        e->pos--;
        out_str("\b \b");
        return;
    }
    delete_at(e, e->pos - 1);
    e->pos--;
    refresh(e);
}

static void delete_forward(Editor* e) {
    if(e->pos >= e->line.len) return;
    delete_at(e, e->pos);
    refresh(e);
}

static void move_left(Editor* e) {
    if(e->pos == 0) return;
    e->pos--;
    out_str("\x1b[D");
}

static void move_right(Editor* e) {
    if(e->pos >= e->line.len) return;
    out(e->line.data + e->pos, 1);
    e->pos++;
}

static void move_home(Editor* e) {
    e->pos = 0;
    refresh(e);
}

static void move_end(Editor* e) {
    e->pos = e->line.len;
    refresh(e);
}

static ReadResult handle_escape(Editor* e) {
    unsigned char kind;
    ReadResult r = read_byte(&kind);
    if(r != READ_OK) return r;
    if(kind != '[' && kind != 'O') return READ_OK;

    char param[ESC_SEQ_MAX] = { 0 };
    size_t np = 0;
    unsigned char final;
    for(;;) {
        r = read_byte(&final);
        if(r != READ_OK) return r;
        if(final < '0' || final > '?') break;
        if(np + 1 < sizeof(param)) param[np++] = (char) final;
    }
    switch(final) {
        case 'C': move_right(e); break;
        case 'D': move_left(e); break;
        case 'H': move_home(e); break;
        case 'F': move_end(e); break;
        case '~':
            if(strcmp(param, "3") == 0) delete_forward(e);
            else if(strcmp(param, "1") == 0 || strcmp(param, "7") == 0) move_home(e);
            else if(strcmp(param, "4") == 0 || strcmp(param, "8") == 0) move_end(e);
            break;
        default: break;
    }
    return READ_OK;
}

static ReadResult handle_key(Editor* e, unsigned char c, bool* done, EditResult* result) {
    switch(c) {
        case '\n':
        case '\r':
            out_str("\n");
            *done = true;
            *result = EDIT_LINE;
            return READ_OK;
        case KEY_CTRL_C:
            out_str("^C\n");
            *done = true;
            *result = EDIT_INTERRUPTED;
            return READ_OK;
        case KEY_CTRL_D:
            if(e->line.len == 0) {
                *done = true;
                *result = EDIT_EOF;
            } else {
                delete_forward(e);
            }
            return READ_OK;
        case KEY_BACKSPACE:
        case KEY_CTRL_H:
            backspace(e);
            return READ_OK;
        case KEY_ESC:
            return handle_escape(e);
        case '\t':
            insert_char(e, '\t');
            return READ_OK;
        default:
            if(c >= KEY_PRINTABLE) insert_char(e, (char)c);
            return READ_OK;
    }
}

EditResult lineedit_read(const char* prompt, Buf* line_out) {
    Editor e = { prompt, { NULL, 0, 0 }, 0 };
    out_str(prompt);

    struct termios saved;
    bool raw = raw_on(&saved);

    EditResult result = EDIT_ERROR;
    bool done = false;
    while(!done) {
        unsigned char c;
        ReadResult r = read_byte(&c);
        if(r == READ_OK) r = handle_key(&e, c, &done, &result);
        if(r == READ_INTR) {
            out_str("^C\n");
            result = EDIT_INTERRUPTED;
            done = true;
        } else if(r == READ_EOF) {
            result = EDIT_EOF;
            done = true;
        } else if(r == READ_FAIL) {
            result = EDIT_ERROR;
            done = true;
        }
    }

    int saved_errno = errno;
    if(raw) check_call(set_mode(&saved), "tcsetattr");
    if(result == EDIT_LINE) {
        buf_add_mem(line_out, e.line.data ? e.line.data : "", e.line.len);
        buf_add_char(line_out, '\n');
    }
    buf_free(&e.line);
    errno = saved_errno;
    return result;
}
