/* TuxFS - minimal JSON reader for the two vault config formats.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_JSON_H
#define TUXFS_JSON_H

#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY,
               JSON_OBJECT } JsonType;

typedef struct Json Json;
struct Json {
    JsonType type;
    char    *text;      /* STRING: value; NUMBER, BOOL: literal as written */
    char    *key;       /* set when the parent is an object */
    Json    *first, *next;
};

Json       *json_parse(const char *data, size_t len);   /* NULL if malformed */
void        json_free(Json *j);                         /* wipes all text */
const Json *json_get(const Json *obj, const char *key);
const char *json_str(const Json *obj, const char *key); /* NULL if absent */
/* Accepts 12 and "12": CryFS writes numbers as strings. */
bool        json_u64(const Json *obj, const char *key, uint64_t *out);
void        json_append_string(GString *out, const char *s);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Json, json_free)

#endif
