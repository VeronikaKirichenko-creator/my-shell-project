// memory.h - выделение памяти с проверкой (er_ = "error-checked")
// и растущая строка Buf, из которой собираются слова и сообщения.
#ifndef MEMORY_H
#define MEMORY_H

#include <stdarg.h>
#include <stddef.h>

// при нехватке памяти функции сами печатают ошибку и завершают процесс,
// поэтому проверять результат на NULL не нужно
void* er_malloc(size_t size);
void* er_realloc(void* ptr, size_t size);
char* er_strdup(const char* s);
char* er_strndup(const char* s, size_t n);

// растущая строка; data всегда заканчивается '\0' (или равна NULL, пока пусто)
typedef struct {
    char* data;
    size_t len;  // длина строки без '\0'
    size_t cap;  // сколько байт выделено
} Buf;

void buf_init(Buf* b);
void buf_free(Buf* b);
void buf_clear(Buf* b);
void buf_add_char(Buf* b, char c);
void buf_add_mem(Buf* b, const char* s, size_t n);
void buf_add_str(Buf* b, const char* s);
void buf_printf(Buf* b, const char* fmt, ...);
void buf_vprintf(Buf* b, const char* fmt, va_list ap);

// забрать готовую строку (никогда не NULL); сам буфер становится пустым
char* buf_take(Buf* b);

#endif
