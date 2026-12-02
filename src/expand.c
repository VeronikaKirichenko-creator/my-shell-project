// раскрытие слов: $имя, $?, разбиение на слова, шаблоны имён.
#include "common.h"
#include "expand.h"
#include "jobs.h"
#include "memory.h"
#include "parser.h"
#include "vars.h"
#include "wildcard.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STATUS_TEXT_SIZE 16 // хватит для любого кода возврата

typedef struct {
    Buf text;
    Buf active;
    bool started;
} Field;

static void field_init(Field* f) {
    buf_init(&f->text);
    buf_init(&f->active);
    f->started = false;
}

static void field_free(Field* f) {
    buf_free(&f->text);
    buf_free(&f->active);
}

static void field_add(Field* f, const char* s, size_t n, bool active) {
    buf_add_mem(&f->text, s, n);
    for(size_t i = 0; i < n; i++) buf_add_char(&f->active, active ? 1 : 0);
    f->started = true;
}

static void field_finish(Field* f, StrList* out, bool glob) {
    const char* text = f->text.data ? f->text.data : "";
    const char* active = f->active.data ? f->active.data : "";
    bool expanded = glob && wildcard_has_pattern(text, active) && wildcard_expand(text, active, out);
    if(!expanded) strlist_add(out, er_strdup(text));
    field_free(f);
    field_init(f);
}

static const char* lookup(const char* name, char* status_text) {
    if(strcmp(name, "?") == 0) {
        (void)snprintf(status_text, STATUS_TEXT_SIZE, "%d", last_status);
        return status_text;
    }
    const char* v = var_get(name);
    return v ? v : "";
}

static bool is_ifs(char c) {
    return c == ' ' || c == '\t' || c == '\n';
}

static void expand_word(const Word* w, StrList* out, bool split_glob) {
    Field f;
    field_init(&f);
    char status_text[STATUS_TEXT_SIZE];
    for(int i = 0; i < w->nparts; i++) {
        const WordPart* p = &w->parts[i];
        switch(p->type) {
            case PART_TEXT:
                field_add(&f, p->text, strlen(p->text), true);
                break;
            case PART_QUOTED:
                field_add(&f, p->text, strlen(p->text), false);
                break;
            case PART_QVAR: {
                const char* v = lookup(p->text, status_text);
                field_add(&f, v, strlen(v), false);
                break;
            }
            case PART_VAR: {
                const char* v = lookup(p->text, status_text);
                if(!split_glob) {
                    field_add(&f, v, strlen(v), false);
                    break;
                }
                for(const char* c = v; *c; c++) {
                    if(is_ifs(*c)) {
                        if(f.started) field_finish(&f, out, true);
                    } else {
                        field_add(&f, c, 1, true);
                    }
                }
                break;
            }
        }
    }
    if(f.started || !split_glob) field_finish(&f, out, split_glob);
    else field_free(&f);
}

bool expand_command(Node* node) {
    free_argv(node);
    StrList args;
    strlist_init(&args);
    for(int i = 0; i < node->nwords; i++) expand_word(&node->words[i], &args, true);
    node->argv = strlist_take(&args);
    return expand_redirs(node->redirs);
}

bool expand_redirs(Redir* list) {
    for(Redir* r = list; r; r = r->next) {
        free(r->target);
        r->target = NULL;
        if(r->type == R_DUP_IN || r->type == R_DUP_OUT) continue;

        StrList fields;
        strlist_init(&fields);
        bool split_glob = r->type != R_HEREDOC && r->type != R_HERESTR;
        expand_word(&r->word, &fields, split_glob);
        if(fields.count != 1) {
            sh_error(r->word.raw ? r->word.raw : "", "ambiguous redirect");
            strlist_free(&fields);
            return false;
        }
        r->target = fields.items[0];
        free(fields.items);
    }
    return true;
}
