// common.c - общие функции: сообщения об ошибках в формате ТЗ
// «mysh: <команда>: <сообщение>» и надёжная запись в дескриптор.
#include "common.h"
#include "memory.h"
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

void sh_error(const char* who, const char* fmt, ...){
    // собираем сообщение целиком, чтобы вывести его одним вызовом write
    Buf msg;
    buf_init(&msg);
    buf_add_str(&msg, SHELL_NAME ": ");
    if(who){
        buf_add_str(&msg, who);
        buf_add_str(&msg, ": ");
    }
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&msg, fmt, ap);
    va_end(ap);
    buf_add_char(&msg, '\n');

    // если не удалось вывести даже ошибку - сообщить уже некуда
    (void)write_all(STDERR_FILENO, msg.data, msg.len);
    buf_free(&msg);
}

void sh_perror(const char* who){
    int saved = errno; // сборка сообщения может испортить errno
    sh_error(who, "%s", strerror(saved));
    errno = saved;
}

int write_all(int fd, const char* data, size_t len){
    while(len > 0){
        ssize_t n = write(fd, data, len);
        if(n < 0){
            if(errno == EINTR) continue; // прерваны сигналом - пишем ещё раз
            return -1;
        }
        // write мог записать не всё - дописываем остаток
        data += n;
        len -= (size_t)n;
    }
    return 0;
}
