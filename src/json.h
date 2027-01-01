#ifndef JSON_H
#define JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    JSON_NULL = 0,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} json_type_t;

typedef struct json_val json_val_t;

typedef struct {
    char *key;
    json_val_t *val;
} json_kv_t;

struct json_val {
    json_type_t type;
    union {
        bool b;
        double num;
        char *str;
        struct {
            json_val_t **items;
            size_t len;
            size_t cap;
        } arr;
        struct {
            json_kv_t *kvs;
            size_t len;
            size_t cap;
        } obj;
    } u;
};

json_val_t *json_parse(const char *src);
void json_free(json_val_t *v);

const json_val_t *json_obj_get(const json_val_t *obj, const char *key);
const char *json_get_str(const json_val_t *obj, const char *key, const char *def);
int64_t json_get_i64(const json_val_t *obj, const char *key, int64_t def);
bool json_get_bool(const json_val_t *obj, const char *key, bool def);

#endif /* JSON_H */
