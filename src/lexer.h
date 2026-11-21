// lexer.h - лексер: превращает текст команды в список лексем
// (слова и операторы). Кавычки при этом удаляются.
#ifndef LEXER_H
#define LEXER_H

#include "common.h"
#include "memory.h"

typedef enum {
    T_WORD,     // слово
    T_IO_NUMBER, // номер дескриптора прямо перед < или > (2 в 2>file)
    T_PIPE,      // |
    T_AMP,       // &
    T_SEMI,      // ;
    T_AND,       // &&
    T_OR,        // ||
    T_LPAREN,    // (
    T_RPAREN,    // )
    T_LESS,      // <
    T_GREAT,     // >
    T_DGREAT,    // >>
    T_DLESS,     // <<   here-doc
    T_TLESS,     // <<<  here-string
    T_LESSAND,   // <&
    T_GREATAND,  // >&
    T_ANDGREAT,  // &>
    T_NEWLINE,   // перевод строки
    T_END        // конец текста
} TokenType;

typedef struct {
    TokenType type;
    char* value;     // слово без кавычек (T_WORD, T_IO_NUMBER)
    char* raw;       // слово, как оно записано в строке (для сообщений)
    bool quoted;     // в слове были кавычки или '\'
    bool assignment; // слово вида ИМЯ=значение (присваивание bash)
} Token;

typedef struct {
    Token* items;
    int count;
    int cap;
} TokenList;

typedef enum {
    LEX_OK,    // текст разобран, последняя лексема - T_END
    LEX_MORE,  // незакрытая кавычка или '\' в конце: нужна следующая строка
    LEX_ERROR  // ошибка; текст в *error (освободить free)
} LexResult;

// разбить text на лексемы; at_eof - продолжения ввода не будет,
// тогда незакрытая кавычка - ошибка, а не LEX_MORE
LexResult lex_line(const char* text, bool at_eof, TokenList* out, char** error);

void tokens_free(TokenList* list);

// текст лексемы для сообщения об ошибке ("|", "newline", слово)
const char* token_text(const Token* t);

// лексемы в читаемом виде для --dump-tokens (освободить free)
char* tokens_to_text(const TokenList* list);

// обработать текст here-doc: если ограничитель был без кавычек,
// '\' перед $ ` \ и переводом строки снимается, а подстановки $... - ошибка
char* heredoc_text(const char* body, bool quoted, char** error);

// дописать строку s в кавычках, с \n \t \" вместо спецсимволов (отладочный вывод)
void add_quoted(Buf* out, const char* s);

#endif
