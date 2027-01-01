#include "json.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    int depth;
} parser_t;

static void skip_ws(parser_t *ps) {
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r' || *ps->p == '\n') {
        ps->p++;
    }
}

static json_val_t *new_val(json_type_t t) {
    json_val_t *v = (json_val_t *)calloc(1, sizeof(json_val_t));
    if (v) v->type = t;
    return v;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void append_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
    if (*len + 8 >= *cap) {
        size_t ncap = (*cap == 0) ? 64 : (*cap * 2);
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return;
        *buf = nb;
        *cap = ncap;
    }
    if (cp < 0x80) {
        (*buf)[(*len)++] = (char)cp;
    } else if (cp < 0x800) {
        (*buf)[(*len)++] = (char)(0xC0 | (cp >> 6));
        (*buf)[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        (*buf)[(*len)++] = (char)(0xE0 | (cp >> 12));
        (*buf)[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        (*buf)[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        (*buf)[(*len)++] = (char)(0xF0 | (cp >> 18));
        (*buf)[(*len)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        (*buf)[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        (*buf)[(*len)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static char *parse_string_raw(parser_t *ps) {
    if (*ps->p != '"') return NULL;
    ps->p++;
    size_t cap = 64, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;

    while (*ps->p && *ps->p != '"') {
        unsigned char c = (unsigned char)*ps->p++;
        if (c == '\\') {
            char esc = *ps->p++;
            if (!esc) { free(buf); return NULL; }
            switch (esc) {
                case '"':  append_utf8(&buf, &len, &cap, '"'); break;
                case '\\': append_utf8(&buf, &len, &cap, '\\'); break;
                case '/':  append_utf8(&buf, &len, &cap, '/'); break;
                case 'b':  append_utf8(&buf, &len, &cap, '\b'); break;
                case 'f':  append_utf8(&buf, &len, &cap, '\f'); break;
                case 'n':  append_utf8(&buf, &len, &cap, '\n'); break;
                case 'r':  append_utf8(&buf, &len, &cap, '\r'); break;
                case 't':  append_utf8(&buf, &len, &cap, '\t'); break;
                case 'u': {
                    int hs[4];
                    for (int k = 0; k < 4; k++) {
                        hs[k] = hex_val(ps->p[k]);
                        if (hs[k] < 0) { free(buf); return NULL; }
                    }
                    int h0 = hs[0], h1 = hs[1], h2 = hs[2], h3 = hs[3];
                    uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    ps->p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && ps->p[0] == '\\' && ps->p[1] == 'u') {
                        int l0 = hex_val(ps->p[2]), l1 = hex_val(ps->p[3]),
                            l2 = hex_val(ps->p[4]), l3 = hex_val(ps->p[5]);
                        if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                            uint32_t lo = (uint32_t)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                ps->p += 6;
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            }
                        }
                    }
                    append_utf8(&buf, &len, &cap, cp);
                    break;
                }
                default:
                    append_utf8(&buf, &len, &cap, (unsigned char)esc);
                    break;
            }
        } else {
            if (len + 2 >= cap) {
                cap *= 2;
                char *nb = (char *)realloc(buf, cap);
                if (!nb) { free(buf); return NULL; }
                buf = nb;
            }
            buf[len++] = (char)c;
        }
    }
    if (*ps->p != '"') { free(buf); return NULL; }
    ps->p++;
    buf[len] = '\0';
    return buf;
}

static json_val_t *parse_value(parser_t *ps);

static json_val_t *parse_array(parser_t *ps) {
    ps->p++; /* '[' */
    json_val_t *v = new_val(JSON_ARRAY);
    if (!v) return NULL;
    skip_ws(ps);
    if (*ps->p == ']') { ps->p++; return v; }
    while (1) {
        skip_ws(ps);
        json_val_t *item = parse_value(ps);
        if (!item) { json_free(v); return NULL; }
        if (v->u.arr.len == v->u.arr.cap) {
            size_t ncap = v->u.arr.cap ? v->u.arr.cap * 2 : 8;
            json_val_t **ni = (json_val_t **)realloc(v->u.arr.items, ncap * sizeof(json_val_t *));
            if (!ni) { json_free(item); json_free(v); return NULL; }
            v->u.arr.items = ni;
            v->u.arr.cap = ncap;
        }
        v->u.arr.items[v->u.arr.len++] = item;
        skip_ws(ps);
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == ']') { ps->p++; return v; }
        json_free(v);
        return NULL;
    }
}

static json_val_t *parse_object(parser_t *ps) {
    ps->p++; /* '{' */
    json_val_t *v = new_val(JSON_OBJECT);
    if (!v) return NULL;
    skip_ws(ps);
    if (*ps->p == '}') { ps->p++; return v; }
    while (1) {
        skip_ws(ps);
        char *key = parse_string_raw(ps);
        if (!key) { json_free(v); return NULL; }
        skip_ws(ps);
        if (*ps->p != ':') { free(key); json_free(v); return NULL; }
        ps->p++;
        skip_ws(ps);
        json_val_t *val = parse_value(ps);
        if (!val) { free(key); json_free(v); return NULL; }
        if (v->u.obj.len == v->u.obj.cap) {
            size_t ncap = v->u.obj.cap ? v->u.obj.cap * 2 : 8;
            json_kv_t *nk = (json_kv_t *)realloc(v->u.obj.kvs, ncap * sizeof(json_kv_t));
            if (!nk) { free(key); json_free(val); json_free(v); return NULL; }
            v->u.obj.kvs = nk;
            v->u.obj.cap = ncap;
        }
        v->u.obj.kvs[v->u.obj.len].key = key;
        v->u.obj.kvs[v->u.obj.len].val = val;
        v->u.obj.len++;
        skip_ws(ps);
        if (*ps->p == ',') { ps->p++; continue; }
        if (*ps->p == '}') { ps->p++; return v; }
        json_free(v);
        return NULL;
    }
}

static json_val_t *parse_value(parser_t *ps) {
    if (ps->depth > 64) return NULL;
    skip_ws(ps);
    char c = *ps->p;
    if (c == '{') {
        ps->depth++;
        json_val_t *r = parse_object(ps);
        ps->depth--;
        return r;
    }
    if (c == '[') {
        ps->depth++;
        json_val_t *r = parse_array(ps);
        ps->depth--;
        return r;
    }
    if (c == '"') {
        char *s = parse_string_raw(ps);
        if (!s) return NULL;
        json_val_t *v = new_val(JSON_STRING);
        if (!v) { free(s); return NULL; }
        v->u.str = s;
        return v;
    }
    if (strncmp(ps->p, "true", 4) == 0) {
        ps->p += 4;
        json_val_t *v = new_val(JSON_BOOL);
        if (v) v->u.b = true;
        return v;
    }
    if (strncmp(ps->p, "false", 5) == 0) {
        ps->p += 5;
        json_val_t *v = new_val(JSON_BOOL);
        if (v) v->u.b = false;
        return v;
    }
    if (strncmp(ps->p, "null", 4) == 0) {
        ps->p += 4;
        return new_val(JSON_NULL);
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        char *end = NULL;
        double d = strtod(ps->p, &end);
        if (end == ps->p) return NULL;
        ps->p = end;
        json_val_t *v = new_val(JSON_NUMBER);
        if (v) v->u.num = d;
        return v;
    }
    return NULL;
}

json_val_t *json_parse(const char *src) {
    if (!src) return NULL;
    parser_t ps = { src, 0 };
    return parse_value(&ps);
}

void json_free(json_val_t *v) {
    if (!v) return;
    if (v->type == JSON_STRING) {
        free(v->u.str);
    } else if (v->type == JSON_ARRAY) {
        for (size_t i = 0; i < v->u.arr.len; i++) json_free(v->u.arr.items[i]);
        free(v->u.arr.items);
    } else if (v->type == JSON_OBJECT) {
        for (size_t i = 0; i < v->u.obj.len; i++) {
            free(v->u.obj.kvs[i].key);
            json_free(v->u.obj.kvs[i].val);
        }
        free(v->u.obj.kvs);
    }
    free(v);
}

const json_val_t *json_obj_get(const json_val_t *obj, const char *key) {
    if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.kvs[i].key, key) == 0) {
            return obj->u.obj.kvs[i].val;
        }
    }
    return NULL;
}

const char *json_get_str(const json_val_t *obj, const char *key, const char *def) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_STRING && v->u.str) return v->u.str;
    return def;
}

int64_t json_get_i64(const json_val_t *obj, const char *key, int64_t def) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_NUMBER) return (int64_t)v->u.num;
    return def;
}

bool json_get_bool(const json_val_t *obj, const char *key, bool def) {
    const json_val_t *v = json_obj_get(obj, key);
    if (v && v->type == JSON_BOOL) return v->u.b;
    return def;
}
