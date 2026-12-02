#include "common.h"
#include "memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUF_START_SIZE 32 

static void out_of_memory(void) {
    static const char msg[] = SHELL_NAME ": out of memory\n";
    (void)write_all(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(STATUS_FAIL);
}

void* er_malloc(size_t size) {
    void* p = malloc(size ? size : 1);
    if(p == NULL) out_of_memory();
    return p;
}

void* er_realloc(void* ptr, size_t size) {
    void* p = realloc(ptr, size ? size : 1);
    if(p == NULL) out_of_memory();
    return p;
}

char* er_strdup(const char* s) {
    return er_strndup(s, strlen(s));
}

char* er_strndup(const char* s, size_t n) {
    char* p = er_malloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void buf_init(Buf* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf* b) {
    free(b->data);
    buf_init(b);
}

void buf_clear(Buf* b) {
    b->len = 0;
    if(b->data) b->data[0] = '\0';
}

static void buf_reserve(Buf* b, size_t extra) {
    size_t need = b->len + extra + 1;
    if(need <= b->cap) return;
    size_t cap = b->cap ? b->cap : BUF_START_SIZE;
    while(cap < need) cap *= 2;
    b->data = er_realloc(b->data, cap);
    b->cap = cap;
}

void buf_add_char(Buf* b, char c) {
    buf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void buf_add_mem(Buf* b, const char* s, size_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_add_str(Buf* b, const char* s) {
    buf_add_mem(b, s, strlen(s));
}

void buf_vprintf(Buf* b, const char* fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy); // NOLINT(clang-analyzer-valist.Uninitialized)
    va_end(copy);
    if(n < 0) return;
    buf_reserve(b, (size_t)n);
    (void)vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    b->len += (size_t)n;
}

void buf_printf(Buf* b, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(b, fmt, ap);
    va_end(ap);
}

char* buf_take(Buf* b) {
    char* s = b->data ? b->data : er_strdup("");
    buf_init(b);
    return s;
}

void strlist_init(StrList* l) {
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void strlist_free(StrList* l) {
    for(int i = 0; i < l->count; i++) free(l->items[i]);
    free(l->items);
    strlist_init(l);
}

void strlist_add(StrList* l, char* s) {
    if(l->count + 1 >= l->cap) {
        l->cap = l->cap ? l->cap * 2 : BUF_START_SIZE;
        l->items = er_realloc(l->items, (size_t)l->cap * sizeof(char*));
    }
    l->items[l->count++] = s;
    l->items[l->count] = NULL;
}

char** strlist_take(StrList* l) {
    char** items = l->items;
    if(items == NULL) {
        items = er_malloc(sizeof(char*));
        items[0] = NULL;
    }
    strlist_init(l);
    return items;
}
