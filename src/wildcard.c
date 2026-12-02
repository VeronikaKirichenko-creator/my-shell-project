#include "common.h"
#include "wildcard.h"
#include "memory.h"
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    const char* text;
    const char* active;
    size_t len;
} Component;

static bool is_special(const char* p, const char* a, size_t i, char c) {
    return a[i] && p[i] == c;
}

bool wildcard_has_pattern(const char* word, const char* active) {
    for(size_t i = 0; word[i]; i++) {
        if(active[i] && (word[i] == '*' || word[i] == '?' || word[i] == '[')) return true;
    }
    return false;
}

static int match_class(const char* p, const char* a, size_t len, unsigned char c, size_t* used) {
    size_t i = 1;
    bool negate = false;
    if(i < len && a[i] && (p[i] == '!' || p[i] == '^')) {
        negate = true;
        i++;
    }
    bool found = false;
    bool first = true;
    while(i < len && (first || p[i] != ']')) {
        first = false;
        unsigned char lo = (unsigned char)p[i];
        if(i + 2 < len && p[i + 1] == '-' && p[i + 2] != ']') {
            unsigned char hi = (unsigned char)p[i + 2];
            if(c >= lo && c <= hi) found = true;
            i += 3;
        } else {
            if(c == lo) found = true;
            i++;
        }
    }
    if(i >= len) return -1;
    *used = i + 1;
    return found != negate;
}

static bool match_one(const char* p, const char* a, size_t len, size_t* i, char ch) {
    if(is_special(p, a, *i, '?')) {
        (*i)++;
        return true;
    }
    if(is_special(p, a, *i, '[')) {
        size_t used = 0;
        int r = match_class(p + *i, a + *i, len - *i, (unsigned char)ch, &used);
        if(r >= 0) {
            *i += used;
            return r == 1;
        }
    }
    if(p[*i] != ch) return false;
    (*i)++;
    return true;
}

static bool match_star(const char* p, const char* a, size_t len, size_t i, const char* s) {
    while(i < len && is_special(p, a, i, '*')) i++;
    if(i == len) return true;
    for(const char* t = s;; t++) {
        if(wildcard_match(p + i, a + i, len - i, t)) return true;
        if(*t == '\0') return false;
    }
}

bool wildcard_match(const char* pattern, const char* active, size_t len, const char* name) {
    size_t i = 0;
    const char* s = name;
    while(i < len) {
        if(is_special(pattern, active, i, '*')) return match_star(pattern, active, len, i, s);
        if(*s == '\0' || !match_one(pattern, active, len, &i, *s)) return false;
        s++;
    }
    return *s == '\0';
}

static char* join_path(const char* prefix, const char* name, size_t name_len) {
    Buf b;
    buf_init(&b);
    buf_add_str(&b, prefix);
    if(prefix[0] != '\0' && prefix[strlen(prefix) - 1] != '/') buf_add_char(&b, '/');
    buf_add_mem(&b, name, name_len);
    return buf_take(&b);
}

static bool path_exists(const char* path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static bool is_directory(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool component_has_pattern(const Component* c) {
    for(size_t i = 0; i < c->len; i++) {
        if(c->active[i] && (c->text[i] == '*' || c->text[i] == '?' || c->text[i] == '[')) return true;
    }
    return false;
}

static void expand_from(const char* prefix, const Component* comps, int n, int k, StrList* out);

static void read_matches(const char* prefix, const Component* c, StrList* names) {
    const char* dirname = prefix[0] ? prefix : ".";
    DIR* dir = opendir(dirname);
    if(dir == NULL) return;
    for(;;) {
        errno = 0;
        struct dirent* e = readdir(dir);
        if(e == NULL) {
            if(errno != 0) sh_perror(dirname);
            break;
        }
        const char* name = e->d_name;
        if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if(name[0] == '.' && c->text[0] != '.') continue;
        if(wildcard_match(c->text, c->active, c->len, name)) strlist_add(names, er_strdup(name));
    }
    check_call(closedir(dir), "closedir");
}

static void expand_pattern(const char* prefix, const Component* comps, int n, int k, StrList* out) {
    StrList names;
    strlist_init(&names);
    read_matches(prefix, &comps[k], &names);
    for(int i = 0; i < names.count; i++) {
        char* path = join_path(prefix, names.items[i], strlen(names.items[i]));
        if(k + 1 == n) {
            strlist_add(out, path);
            continue;
        }
        if(is_directory(path)) expand_from(path, comps, n, k + 1, out);
        free(path);
    }
    strlist_free(&names);
}

static void expand_from(const char* prefix, const Component* comps, int n, int k, StrList* out) {
    if(k == n) {
        strlist_add(out, er_strdup(prefix));
        return;
    }
    const Component* c = &comps[k];
    if(c->len == 0) {
        if(!is_directory(prefix[0] ? prefix : ".")) return;
        Buf b;
        buf_init(&b);
        buf_add_str(&b, prefix);
        buf_add_char(&b, '/');
        char* path = buf_take(&b);
        expand_from(path, comps, n, k + 1, out);
        free(path);
        return;
    }
    if(component_has_pattern(c)) {
        expand_pattern(prefix, comps, n, k, out);
        return;
    }
    char* path = join_path(prefix, c->text, c->len);
    if(k + 1 < n || path_exists(path)) expand_from(path, comps, n, k + 1, out);
    free(path);
}

static int compare_strings(const void* x, const void* y) {
    return strcmp(*(char* const*)x, *(char* const*)y);
}

bool wildcard_expand(const char* pattern, const char* active, StrList* out) {
    size_t total = strlen(pattern);
    Component* comps = er_malloc((total + 1) * sizeof(Component));
    int n = 0;
    size_t start = (pattern[0] == '/') ? 1 : 0;
    for(size_t i = start;; i++) {
        if(pattern[i] == '/' || pattern[i] == '\0') {
            comps[n].text = pattern + start;
            comps[n].active = active + start;
            comps[n].len = i - start;
            n++;
            start = i + 1;
            if(pattern[i] == '\0') break;
        }
    }

    StrList found;
    strlist_init(&found);
    expand_from(pattern[0] == '/' ? "/" : "", comps, n, 0, &found);
    free(comps);

    if(found.count == 0) {
        strlist_free(&found);
        return false;
    }
    qsort(found.items, (size_t)found.count, sizeof(char*), compare_strings);
    for(int i = 0; i < found.count; i++) strlist_add(out, found.items[i]);
    free(found.items);
    return true;
}
