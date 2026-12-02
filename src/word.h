#ifndef WORD_H
#define WORD_H

#include "common.h"

void word_init(Word* w);

void word_free(Word* w);

Word word_copy(const Word* w);

void word_add_text(Word* w, PartType type, const char* text, size_t n);

void word_add_var(Word* w, PartType type, const char* name, size_t n);

bool word_is_plain(const Word* w);

#endif
