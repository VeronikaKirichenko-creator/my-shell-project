#ifndef MEMORY_H
#define MEMORY_H

#include <stdarg.h>
#include <stddef.h>

void* er_malloc(size_t size);
void* er_realloc(void* ptr, size_t size);
char* er_strdup(const char* s);
char* er_strndup(const char* s, size_t n);

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf* b);
void buf_free(Buf* b);
void buf_clear(Buf* b);
void buf_add_char(Buf* b, char c);
void buf_add_mem(Buf* b, const char* s, size_t n);
void buf_add_str(Buf* b, const char* s);
void buf_printf(Buf* b, const char* fmt, ...);
void buf_vprintf(Buf* b, const char* fmt, va_list ap);

char* buf_take(Buf* b);

typedef struct {
    char** items;
    int count;
    int cap;
} StrList;

void strlist_init(StrList* l);
void strlist_free(StrList* l);
void strlist_add(StrList* l, char* s);

char** strlist_take(StrList* l);

#endif
