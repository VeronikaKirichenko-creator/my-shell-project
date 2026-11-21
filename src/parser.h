// parser.h - парсер: строит дерево команд (Node) из списка лексем
// методом рекурсивного спуска. Системных вызовов не делает.
#ifndef PARSER_H
#define PARSER_H

#include "common.h"
#include "lexer.h"

typedef enum {
    PARSE_OK,    // *out - дерево (NULL, если строка пустая)
    PARSE_MORE,  // команда не закончена (после | && || или внутри скобок)
    PARSE_ERROR  // синтаксическая ошибка, текст в *error
} ParseResult;

// разобрать одну командную строку; at_eof - продолжения не будет
ParseResult parse_line(TokenList* tokens, bool at_eof, Node** out, char** error);

// освободить дерево целиком
void free_tree(Node* node);

// вписать тексты here-doc в дерево по порядку (строки переходят во владение дерева)
void fill_heredocs(Node* node, char** bodies, int* next);

// текст команды по дереву: "sleep 10 | cat" (для имени задания; освободить free)
char* tree_to_text(Node* node);

// дерево в читаемом виде для --dump-ast (освободить free)
char* tree_dump(Node* node);

#endif
