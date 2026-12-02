#include "common.h"
#include "word.h"
#include "memory.h"
#include <stdlib.h>
#include <string.h>

void word_init(Word* w) {
    w->raw = NULL;
    w->parts = NULL;
    w->nparts = 0;
}

void word_free(Word* w) {
    for(int i = 0; i < w->nparts; i++) free(w->parts[i].text);
    free(w->parts);
    free(w->raw);
    word_init(w);
}

Word word_copy(const Word* w) {
    Word c;
    word_init(&c);
    c.raw = w->raw ? er_strdup(w->raw) : NULL;
    if(w->nparts > 0) {
        c.parts = er_malloc((size_t)w->nparts * sizeof(WordPart));
        for(int i = 0; i < w->nparts; i++) {
            c.parts[i].type = w->parts[i].type;
            c.parts[i].text = er_strdup(w->parts[i].text);
        }
        c.nparts = w->nparts;
    }
    return c;
}

static WordPart* add_part(Word* w, PartType type) {
    w->parts = er_realloc(w->parts, (size_t)(w->nparts + 1) * sizeof(WordPart));
    WordPart* p = &w->parts[w->nparts++];
    p->type = type;
    p->text = er_strdup("");
    return p;
}

void word_add_text(Word* w, PartType type, const char* text, size_t n) {
    WordPart* last = w->nparts > 0 ? &w->parts[w->nparts - 1] : NULL;
    if(last == NULL || last->type != type) last = add_part(w, type);
    size_t old = strlen(last->text);
    last->text = er_realloc(last->text, old + n + 1);
    memcpy(last->text + old, text, n);
    last->text[old + n] = '\0';
}

void word_add_var(Word* w, PartType type, const char* name, size_t n) {
    WordPart* p = add_part(w, type);
    free(p->text);
    p->text = er_strndup(name, n);
}

bool word_is_plain(const Word* w) {
    return w->nparts == 1 && w->parts[0].type == PART_TEXT;
}
