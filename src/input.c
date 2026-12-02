//построчное чтение команд с терминала, из файла, канала или строки -c.
#include "common.h"
#include "input.h"
#include "jobs.h"
#include "lineedit.h"
#include "signals.h"
#include "state.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define READ_CHUNK 4096 // размер блока для обычных файлов

void reader_from_fd(Reader* r, int fd, bool interactive) {
    memset(r, 0, sizeof(*r));
    r->fd = fd;
    r->interactive = interactive;
    struct stat st;
    if(!interactive && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && lseek(fd, 0, SEEK_CUR) >= 0) {
        r->seekable = true;
    }
}

void reader_from_string(Reader* r, const char* s) {
    memset(r, 0, sizeof(*r));
    r->fd = -1;
    r->str = s;
}

void reader_free(Reader* r) {
    free(r->pending);
    r->pending = NULL;
    r->pending_len = 0;
    r->pending_pos = 0;
}

static LineResult getline_string(Reader* r, Buf* line) {
    const char* p = r->str + r->str_pos;
    if(*p == '\0') return LINE_EOF;
    const char* nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p) + 1 : strlen(p);
    buf_add_mem(line, p, n);
    r->str_pos += n;
    return LINE_OK;
}

static ssize_t read_waiting(Reader* r, char* buf, size_t size, bool* interrupted) {
    for(;;) {
        WaitResult w = signals_wait_input(r->fd, r->interactive);
        if(w == WAIT_INTERRUPT) {
            *interrupted = true;
            return -1;
        }
        if(w == WAIT_CHILD) {
            jobs_update();
            continue;
        }
        ssize_t n = read(r->fd, buf, size);
        if(n >= 0 || errno != EINTR) return n;
    }
}

static bool take_pending(Reader* r, Buf* line) {
    const char* p = r->pending + r->pending_pos;
    size_t avail = r->pending_len - r->pending_pos;
    const char* nl = memchr(p, '\n', avail);
    size_t n = nl ? (size_t)(nl - p) + 1 : avail;
    buf_add_mem(line, p, n);
    r->pending_pos += n;
    return nl != NULL;
}

static void keep_rest(Reader* r, const char* extra, size_t rest) {
    if(r->seekable && lseek(r->fd, -(off_t)rest, SEEK_CUR) >= 0) return;
    free(r->pending);
    r->pending = er_malloc(rest);
    memcpy(r->pending, extra, rest);
    r->pending_len = rest;
    r->pending_pos = 0;
}

static LineResult getline_fd(Reader* r, Buf* line) {
    size_t start = line->len;
    for(;;) {
        if(r->pending_pos < r->pending_len) {
            if(take_pending(r, line)) return LINE_OK;
            continue;
        }

        char buf[READ_CHUNK];
        size_t want = r->seekable ? sizeof(buf) : 1;
        bool interrupted = false;
        ssize_t n = read_waiting(r, buf, want, &interrupted);
        if(interrupted) {
            r->pending_pos = r->pending_len = 0;
            return LINE_INTERRUPTED;
        }
        if(n < 0) return LINE_ERROR;
        if(n == 0) return line->len > start ? LINE_OK : LINE_EOF;

        const char* nl = memchr(buf, '\n', (size_t)n);
        size_t take = nl ? (size_t)(nl - buf) + 1 : (size_t)n;
        buf_add_mem(line, buf, take);
        if((size_t)n > take) keep_rest(r, buf + take, (size_t)n - take);
        if(nl) return LINE_OK;
    }
}

static LineResult getline_tty(const char* prompt, Buf* line) {
    switch(lineedit_read(prompt, line)) {
        case EDIT_LINE: return LINE_OK;
        case EDIT_EOF: return LINE_EOF;
        case EDIT_INTERRUPTED: return LINE_INTERRUPTED;
        default: return LINE_ERROR;
    }
}

LineResult reader_getline(Reader* r, Buf* line, const char* prompt) {
    if(r->fd < 0) return getline_string(r, line);
    if(r->interactive) return getline_tty(prompt, line);
    return getline_fd(r, line);
}
