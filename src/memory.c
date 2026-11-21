// memory.c - выделение памяти с проверкой и строковый буфер Buf.
#include "common.h"
#include "memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUF_START_SIZE 32 // начальный размер буфера, дальше растёт вдвое

// памяти нет - продолжать работу шелл не может
static void out_of_memory(void){
    static const char msg[] = SHELL_NAME ": out of memory\n";
    (void)write_all(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(STATUS_FAIL);
}

void* er_malloc(size_t size){
    void* p = malloc(size ? size : 1); // malloc(0) может вернуть NULL - просим хотя бы 1 байт
    if(p == NULL) out_of_memory();
    return p;
}

void* er_realloc(void* ptr, size_t size){
    void* p = realloc(ptr, size ? size : 1);
    if(p == NULL) out_of_memory();
    return p;
}

char* er_strdup(const char* s){
    return er_strndup(s, strlen(s));
}

char* er_strndup(const char* s, size_t n){
    char* p = er_malloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void buf_init(Buf* b){
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf* b){
    free(b->data);
    buf_init(b);
}

void buf_clear(Buf* b){
    b->len = 0;
    if(b->data) b->data[0] = '\0';
}

// убедиться, что поместится ещё extra символов и '\0'
static void buf_reserve(Buf* b, size_t extra){
    size_t need = b->len + extra + 1;
    if(need <= b->cap) return;
    size_t cap = b->cap ? b->cap : BUF_START_SIZE;
    while(cap < need) cap *= 2;
    b->data = er_realloc(b->data, cap);
    b->cap = cap;
}

void buf_add_char(Buf* b, char c){
    buf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void buf_add_mem(Buf* b, const char* s, size_t n){
    buf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_add_str(Buf* b, const char* s){
    buf_add_mem(b, s, strlen(s));
}

void buf_vprintf(Buf* b, const char* fmt, va_list ap){
    // сначала узнаём длину результата, потом печатаем в буфер
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if(n < 0) return;
    buf_reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    b->len += (size_t)n;
}

void buf_printf(Buf* b, const char* fmt, ...){
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(b, fmt, ap);
    va_end(ap);
}

char* buf_take(Buf* b){
    char* s = b->data ? b->data : er_strdup("");
    buf_init(b);
    return s;
}
