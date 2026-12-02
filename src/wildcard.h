#ifndef WILDCARD_H
#define WILDCARD_H

#include "common.h"
#include "memory.h"

bool wildcard_has_pattern(const char* word, const char* active);

bool wildcard_match(const char* pattern, const char* active, size_t len, const char* name);

bool wildcard_expand(const char* pattern, const char* active, StrList* out);

#endif
