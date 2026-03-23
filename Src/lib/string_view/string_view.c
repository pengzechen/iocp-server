#include "string_view.h"

#include <assert.h>
#include "../mem.h"  /* LIB_MEMCPY, LIB_MEMCMP, LIB_STRLEN */

/* avoid <ctype.h>: classify ASCII whitespace directly */
#define SV_IS_SPACE(c) \
    ((c) == ' ' || (c) == '\t' || (c) == '\n' || \
     (c) == '\r' || (c) == '\f' || (c) == '\v')

/* -----------------------------------------------------------------------
 * Construction
 * ----------------------------------------------------------------------- */

string_view sv_from_cstr(const char *s)
{
    assert(s != NULL);
    return (string_view){ s, LIB_STRLEN(s) };
}

string_view sv_from_parts(const char *data, size_t len)
{
    assert(data != NULL || len == 0);
    return (string_view){ data, len };
}

/* -----------------------------------------------------------------------
 * Query
 * ----------------------------------------------------------------------- */

bool sv_is_null(string_view sv)
{
    return sv.data == NULL;
}

bool sv_is_empty(string_view sv)
{
    return sv.len == 0;
}

char sv_at(string_view sv, size_t i)
{
    assert(i < sv.len);
    return sv.data[i];
}

char sv_front(string_view sv)
{
    assert(sv.len > 0);
    return sv.data[0];
}

char sv_back(string_view sv)
{
    assert(sv.len > 0);
    return sv.data[sv.len - 1];
}

/* -----------------------------------------------------------------------
 * Comparison
 * ----------------------------------------------------------------------- */

bool sv_equal(string_view a, string_view b)
{
    if (a.len != b.len) return false;
    return LIB_MEMCMP(a.data, b.data, a.len) == 0;
}

bool sv_equal_cstr(string_view sv, const char *cstr)
{
    assert(cstr != NULL);
    return sv_equal(sv, sv_from_cstr(cstr));
}

int sv_compare(string_view a, string_view b)
{
    size_t min_len = a.len < b.len ? a.len : b.len;
    int r = (min_len > 0) ? LIB_MEMCMP(a.data, b.data, min_len) : 0;
    if (r != 0) return r;
    if (a.len < b.len) return -1;
    if (a.len > b.len) return  1;
    return 0;
}

bool sv_starts_with(string_view sv, string_view prefix)
{
    if (prefix.len > sv.len) return false;
    return LIB_MEMCMP(sv.data, prefix.data, prefix.len) == 0;
}

bool sv_ends_with(string_view sv, string_view suffix)
{
    if (suffix.len > sv.len) return false;
    return LIB_MEMCMP(sv.data + sv.len - suffix.len, suffix.data, suffix.len) == 0;
}

bool sv_contains(string_view sv, string_view needle)
{
    return sv_find(sv, needle) != SV_NPOS;
}

/* -----------------------------------------------------------------------
 * Slicing
 * ----------------------------------------------------------------------- */

string_view sv_substr(string_view sv, size_t start, size_t len)
{
    assert(start <= sv.len);
    if (start + len > sv.len) len = sv.len - start;
    return sv_from_parts(sv.data + start, len);
}

string_view sv_slice(string_view sv, size_t start, size_t end)
{
    assert(start <= end);
    assert(end <= sv.len);
    return sv_from_parts(sv.data + start, end - start);
}

string_view sv_remove_prefix(string_view sv, size_t n)
{
    assert(n <= sv.len);
    return sv_from_parts(sv.data + n, sv.len - n);
}

string_view sv_remove_suffix(string_view sv, size_t n)
{
    assert(n <= sv.len);
    return sv_from_parts(sv.data, sv.len - n);
}

string_view sv_trim_left(string_view sv)
{
    while (sv.len > 0 && SV_IS_SPACE((unsigned char)sv.data[0])) {
        sv.data++;
        sv.len--;
    }
    return sv;
}

string_view sv_trim_right(string_view sv)
{
    while (sv.len > 0 && SV_IS_SPACE((unsigned char)sv.data[sv.len - 1])) {
        sv.len--;
    }
    return sv;
}

string_view sv_trim(string_view sv)
{
    sv = sv_trim_left(sv);
    sv = sv_trim_right(sv);
    return sv;
}

/* -----------------------------------------------------------------------
 * Search
 * ----------------------------------------------------------------------- */

size_t sv_find_char(string_view sv, char c)
{
    for (size_t i = 0; i < sv.len; i++) {
        if (sv.data[i] == c) return i;
    }
    return SV_NPOS;
}

size_t sv_find(string_view sv, string_view needle)
{
    if (needle.len == 0) return 0;
    if (needle.len > sv.len) return SV_NPOS;
    for (size_t i = 0; i <= sv.len - needle.len; i++) {
        if (LIB_MEMCMP(sv.data + i, needle.data, needle.len) == 0) return i;
    }
    return SV_NPOS;
}

size_t sv_rfind_char(string_view sv, char c)
{
    for (size_t i = sv.len; i-- > 0; ) {
        if (sv.data[i] == c) return i;
    }
    return SV_NPOS;
}

size_t sv_rfind(string_view sv, string_view needle)
{
    if (needle.len == 0) return sv.len;
    if (needle.len > sv.len) return SV_NPOS;
    for (size_t i = sv.len - needle.len + 1; i-- > 0; ) {
        if (LIB_MEMCMP(sv.data + i, needle.data, needle.len) == 0) return i;
    }
    return SV_NPOS;
}

/* -----------------------------------------------------------------------
 * Split
 * ----------------------------------------------------------------------- */

bool sv_split_on(string_view sv, char delim,
                 string_view *left, string_view *right)
{
    size_t pos = sv_find_char(sv, delim);
    if (pos == SV_NPOS) {
        if (left)  *left  = sv;
        if (right) *right = SV_EMPTY;
        return false;
    }
    if (left)  *left  = sv_from_parts(sv.data, pos);
    if (right) *right = sv_from_parts(sv.data + pos + 1, sv.len - pos - 1);
    return true;
}

bool sv_next_token(string_view *rest, char delim, string_view *token)
{
    assert(rest  != NULL);
    assert(token != NULL);

    if (rest->data == NULL) return false;

    size_t pos = sv_find_char(*rest, delim);
    if (pos == SV_NPOS) {
        *token = *rest;
        *rest  = SV_NULL;   /* mark as exhausted */
    } else {
        *token = sv_from_parts(rest->data, pos);
        rest->data += pos + 1;
        rest->len  -= pos + 1;
    }
    return true;
}

/* -----------------------------------------------------------------------
 * Output
 * ----------------------------------------------------------------------- */

char *sv_to_cstr(string_view sv, char *buf, size_t buflen)
{
    assert(buf    != NULL);
    assert(buflen  > 0);
    size_t n = sv.len < buflen - 1 ? sv.len : buflen - 1;
    LIB_MEMCPY(buf, sv.data, n);
    buf[n] = '\0';
    return buf;
}
