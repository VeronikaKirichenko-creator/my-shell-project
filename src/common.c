// сообщения об ошибках в едином формате и запись в дескриптор.
#include "common.h"
#include "memory.h"
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

void sh_error(const char* who, const char* fmt, ...) {
    Buf msg;
    buf_init(&msg);
    buf_add_str(&msg, SHELL_NAME ": ");
    if(who) {
        buf_add_str(&msg, who);
        buf_add_str(&msg, ": ");
    }
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    buf_add_char(&msg, '\n');

    (void)write_all(STDERR_FILENO, msg.data, msg.len);
    buf_free(&msg);
}

void sh_perror(const char* who) {
    int saved = errno;
    sh_error(who, "%s", strerror(saved));
    errno = saved;
}

void check_call(int rc, const char* who) {
    if(rc < 0) sh_perror(who);
}

void put_stderr(const char* text) {
    (void)write_all(STDERR_FILENO, text, strlen(text));
}

int write_all(int fd, const char* data, size_t len) {
    while(len > 0) {
        ssize_t n = write(fd, data, len);
        if(n < 0) {
            if(errno == EINTR) continue;
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}
