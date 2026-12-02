#ifndef INPUT_H
#define INPUT_H

#include "common.h"
#include "memory.h"

typedef enum {
    LINE_OK,
    LINE_EOF,
    LINE_INTERRUPTED,
    LINE_ERROR
} LineResult;

typedef struct {
    int fd;
    const char* str;
    size_t str_pos;
    bool interactive;
    bool seekable;
    char* pending;
    size_t pending_len;
    size_t pending_pos;
} Reader;

void reader_from_fd(Reader* r, int fd, bool interactive);
void reader_from_string(Reader* r, const char* s);
void reader_free(Reader* r);

LineResult reader_getline(Reader* r, Buf* line, const char* prompt);

#endif
