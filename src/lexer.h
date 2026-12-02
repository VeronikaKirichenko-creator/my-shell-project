#ifndef LEXER_H
#define LEXER_H

#include "common.h"
#include "memory.h"

typedef enum {
    T_WORD,
    T_IO_NUMBER,
    T_PIPE,
    T_PIPEAND,
    T_AMP,
    T_SEMI,
    T_AND,
    T_OR,
    T_LPAREN,
    T_RPAREN,
    T_LESS,
    T_GREAT,
    T_DGREAT,
    T_LESSGREAT,
    T_ANDGREAT,
    T_ANDDGREAT,
    T_DLESS,
    T_TLESS,
    T_LESSAND,
    T_GREATAND,
    T_NEWLINE,
    T_END
} TokenType;

typedef struct {
    TokenType type;
    Word word;
    char* value;
    char* raw;
    bool quoted;
    bool assignment;
} Token;

typedef struct {
    Token* items;
    int count;
    int cap;
} TokenList;

typedef enum {
    LEX_OK,
    LEX_MORE,
    LEX_ERROR
} LexResult;

LexResult lex_line(const char* text, bool at_eof, TokenList* out, char** error);

void tokens_free(TokenList* list);

const char* token_text(const Token* t);

char* tokens_to_text(const TokenList* list);

bool heredoc_word(const char* body, bool quoted, Word* out, char** error);

void add_quoted(Buf* out, const char* s);

void add_word_parts(Buf* out, const Word* w);

#endif
