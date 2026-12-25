/* TuxFS - minimal JSON reader for the two vault config formats.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "json.h"

#include <string.h>

#include "crypto.h"

typedef struct {
    const char *p, *end;
    int depth;
} Parser;

static void skip_ws(Parser *ps)
{
    while (ps->p < ps->end && strchr(" \t\r\n", *ps->p) && *ps->p)
        ps->p++;
}

static bool eat(Parser *ps, char c)
{
    skip_ws(ps);
    if (ps->p >= ps->end || *ps->p != c)
        return false;
    ps->p++;
    return true;
}

static bool hex4(Parser *ps, gunichar *out)
{
    gunichar v = 0;
    if (ps->end - ps->p < 4)
        return false;
    for (int i = 0; i < 4; i++) {
        int d = g_ascii_xdigit_value(*ps->p++);
        if (d < 0)
            return false;
        v = v << 4 | (gunichar)d;
    }
    *out = v;
    return true;
}

static char *parse_string(Parser *ps)
{
    if (!eat(ps, '"'))
        return NULL;
    /* Sized up front so that secrets are not left behind by realloc. */
    const char *q = ps->p;
    while (q < ps->end && *q != '"')
        q += *q == '\\' ? 2 : 1;
    if (q >= ps->end)
        return NULL;
    char *out = g_malloc0((gsize)(q - ps->p) + 7), *o = out;
    while (*ps->p != '"') {
        char c = *ps->p++;
        if ((guchar)c < 0x20)
            goto fail;
        if (c != '\\') {
            *o++ = c;
            continue;
        }
        c = *ps->p++;
        switch (c) {
        case '"': case '\\': case '/': *o++ = c; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'u': {
            gunichar u, lo;
            if (!hex4(ps, &u) || u == 0)
                goto fail;
            if (u >= 0xd800 && u < 0xdc00) {
                if (ps->end - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u')
                    goto fail;
                ps->p += 2;
                if (!hex4(ps, &lo) || lo < 0xdc00 || lo > 0xdfff)
                    goto fail;
                u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
            }
            o += g_unichar_to_utf8(u, o);
            break;
        }
        default:
            goto fail;
        }
        if (ps->p >= ps->end)
            goto fail;
    }
    ps->p++;
    return out;
fail:
    wipe(out, strlen(out));
    g_free(out);
    return NULL;
}

static Json *parse_value(Parser *ps)
{
    skip_ws(ps);
    if (ps->p >= ps->end || ps->depth > 32)
        return NULL;
    Json *j = g_new0(Json, 1);
    char c = *ps->p;
    if (c == '"') {
        j->type = JSON_STRING;
        if (!(j->text = parse_string(ps)))
            goto fail;
    } else if (c == '{' || c == '[') {
        bool obj = c == '{';
        char close = obj ? '}' : ']';
        Json **tail = &j->first;
        j->type = obj ? JSON_OBJECT : JSON_ARRAY;
        ps->p++;
        ps->depth++;
        if (!eat(ps, close)) {
            do {
                char *key = NULL;
                if (obj && (!(key = parse_string(ps)) || !eat(ps, ':'))) {
                    g_free(key);
                    goto fail;
                }
                Json *child = parse_value(ps);
                if (!child) {
                    g_free(key);
                    goto fail;
                }
                child->key = key;
                *tail = child;
                tail = &child->next;
            } while (eat(ps, ','));
            if (!eat(ps, close))
                goto fail;
        }
        ps->depth--;
    } else {
        const char *start = ps->p;
        while (ps->p < ps->end &&
               (g_ascii_isalnum(*ps->p) || strchr("+-.", *ps->p)) && *ps->p)
            ps->p++;
        j->text = g_strndup(start, (gsize)(ps->p - start));
        if (g_str_equal(j->text, "null"))
            j->type = JSON_NULL;
        else if (g_str_equal(j->text, "true") || g_str_equal(j->text, "false"))
            j->type = JSON_BOOL;
        else if (g_ascii_isdigit(c) || c == '-')
            j->type = JSON_NUMBER;
        else
            goto fail;
    }
    return j;
fail:
    json_free(j);
    return NULL;
}

Json *json_parse(const char *data, size_t len)
{
    Parser ps = {data, data + len, 0};
    Json *j = parse_value(&ps);
    skip_ws(&ps);
    if (j && ps.p != ps.end) {
        json_free(j);
        return NULL;
    }
    return j;
}

void json_free(Json *j)
{
    while (j) {
        Json *next = j->next;
        json_free(j->first);
        if (j->text)
            wipe(j->text, strlen(j->text));
        g_free(j->text);
        g_free(j->key);
        g_free(j);
        j = next;
    }
}

const Json *json_get(const Json *obj, const char *key)
{
    if (obj && obj->type == JSON_OBJECT)
        for (const Json *c = obj->first; c; c = c->next)
            if (g_str_equal(c->key, key))
                return c;
    return NULL;
}

const char *json_str(const Json *obj, const char *key)
{
    const Json *j = json_get(obj, key);
    return j && j->type == JSON_STRING ? j->text : NULL;
}

bool json_u64(const Json *obj, const char *key, uint64_t *out)
{
    const Json *j = json_get(obj, key);
    guint64 v;
    if (!j || !j->text || !g_ascii_string_to_unsigned(j->text, 10, 0,
                                                      G_MAXUINT64, &v, NULL))
        return false;
    *out = v;
    return true;
}

void json_append_string(GString *out, const char *s)
{
    g_string_append_c(out, '"');
    for (; *s; s++) {
        guchar c = (guchar)*s;
        if (c == '"' || c == '\\')
            g_string_append_printf(out, "\\%c", c);
        else if (c < 0x20)
            g_string_append_printf(out, "\\u%04x", c);
        else
            g_string_append_c(out, (char)c);
    }
    g_string_append_c(out, '"');
}
