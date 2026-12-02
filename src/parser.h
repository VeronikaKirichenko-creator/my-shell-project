#ifndef PARSER_H
#define PARSER_H

#include "common.h"
#include "lexer.h"

typedef enum {
    PARSE_OK,
    PARSE_MORE,
    PARSE_ERROR
} ParseResult;

ParseResult parse_line(TokenList* tokens, bool at_eof, Node** out, char** error);

void free_tree(Node* node);

void free_argv(Node* node);

void fill_heredocs(Node* node, Word* bodies, int* next);

char* tree_to_text(Node* node);

char* tree_dump(Node* node);

#endif
