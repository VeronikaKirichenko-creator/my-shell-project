// input.c - построчное чтение команд.
//
// Главное правило: не читать дальше конца текущей строки. Команды,
// которые запускает шелл, читают тот же стандартный ввод: в
// `mysh < script` команда `cat` должна получить остаток скрипта. Поэтому:
//   - терминал: read порциями (терминал и так отдаёт по строке);
//   - обычный файл: читаем блок, лишнее отматываем назад через lseek;
//   - канал: читаем по одному байту.
#include "common.h"
#include "input.h"
#include "jobs.h"
#include "signals.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define READ_CHUNK 4096 // размер блока для терминала и обычных файлов

void reader_from_fd(Reader* r, int fd, bool interactive){
    memset(r, 0, sizeof(*r));
    r->fd = fd;
    r->interactive = interactive;
    // обычный файл, в котором можно сдвигать позицию?
    struct stat st;
    if(!interactive && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && lseek(fd, 0, SEEK_CUR) >= 0){
        r->seekable = true;
    }
}

void reader_from_string(Reader* r, const char* s){
    memset(r, 0, sizeof(*r));
    r->fd = -1;
    r->str = s;
}

void reader_free(Reader* r){
    free(r->pending);
    r->pending = NULL;
    r->pending_len = 0;
    r->pending_pos = 0;
}

// режим -c: отдаём строку по кусочкам до '\n'
static LineResult getline_string(Reader* r, Buf* line){
    const char* p = r->str + r->str_pos;
    if(*p == '\0') return LINE_EOF;
    const char* nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p) + 1 : strlen(p);
    buf_add_mem(line, p, n);
    r->str_pos += n;
    return LINE_OK;
}

// read с ожиданием: пока ждём, обрабатываем SIGCHLD и Ctrl+C
static ssize_t read_waiting(Reader* r, char* buf, size_t size, bool* interrupted){
    for(;;){
        WaitResult w = signals_wait_input(r->fd, r->interactive);
        if(w == WAIT_INTERRUPT){
            *interrupted = true;
            return -1;
        }
        if(w == WAIT_CHILD){
            jobs_update(); // фоновый процесс завершился - забираем его сразу
            continue;
        }
        ssize_t n = read(r->fd, buf, size);
        if(n >= 0 || errno != EINTR) return n;
    }
}

static LineResult getline_fd(Reader* r, Buf* line){
    size_t start = line->len;
    for(;;){
        // сначала отдаём то, что осталось от прошлого чтения
        if(r->pending_pos < r->pending_len){
            const char* p = r->pending + r->pending_pos;
            size_t avail = r->pending_len - r->pending_pos;
            const char* nl = memchr(p, '\n', avail);
            size_t n = nl ? (size_t)(nl - p) + 1 : avail;
            buf_add_mem(line, p, n);
            r->pending_pos += n;
            if(nl) return LINE_OK;
            continue;
        }

        char buf[READ_CHUNK];
        size_t want = (r->interactive || r->seekable) ? sizeof(buf) : 1;
        bool interrupted = false;
        ssize_t n = read_waiting(r, buf, want, &interrupted);
        if(interrupted){
            r->pending_pos = r->pending_len = 0; // набранное выбрасываем
            return LINE_INTERRUPTED;
        }
        if(n < 0) return LINE_ERROR;
        if(n == 0) return line->len > start ? LINE_OK : LINE_EOF; // последняя строка без '\n'

        const char* nl = memchr(buf, '\n', (size_t)n);
        size_t take = nl ? (size_t)(nl - buf) + 1 : (size_t)n;
        buf_add_mem(line, buf, take);
        size_t rest = (size_t)n - take;
        if(rest > 0){
            // лишнее: в файле отматываем позицию назад, иначе сохраняем у себя
            if(!r->seekable || lseek(r->fd, -(off_t)rest, SEEK_CUR) < 0){
                free(r->pending);
                r->pending = er_malloc(rest);
                memcpy(r->pending, buf + take, rest);
                r->pending_len = rest;
                r->pending_pos = 0;
            }
        }
        if(nl) return LINE_OK;
    }
}

LineResult reader_getline(Reader* r, Buf* line){
    if(r->fd < 0) return getline_string(r, line);
    return getline_fd(r, line);
}
