#ifndef STRING_VIEW_H
#define STRING_VIEW_H

#include <stddef.h>
#include <stdbool.h>

/* -----------------------------------------------------------------------
 * Core type
 * ----------------------------------------------------------------------- */

typedef struct {
    const char *data;
    size_t      len;
} string_view;

/* -----------------------------------------------------------------------
 * Constants / helper macros
 * ----------------------------------------------------------------------- */

/** Sentinel: "not found" return value for search functions. */
#define SV_NPOS   ((size_t)-1)

/** A view with data == NULL (distinct from empty). */
#define SV_NULL   ((string_view){NULL, 0})

/** A view with len == 0 but non-NULL data. */
#define SV_EMPTY  ((string_view){"", 0})

/**
 * Construct from a string literal — length computed at compile time.
 * ONLY pass string literals; do NOT pass variables.
 */
#define SV(literal) ((string_view){(literal), sizeof(literal) - 1})

/** printf / fprintf companion. */
#define SV_FMT        "%.*s"
#define SV_ARG(sv)    (int)(sv).len, (sv).data

/* -----------------------------------------------------------------------
 * Construction
 * ----------------------------------------------------------------------- */

/** From a NUL-terminated C string (runs strlen at runtime). */
string_view sv_from_cstr(const char *s);

/** From a pointer and explicit length — the most primitive constructor. */
string_view sv_from_parts(const char *data, size_t len);

/* -----------------------------------------------------------------------
 * Query
 * ----------------------------------------------------------------------- */

bool sv_is_null(string_view sv);          /**< data == NULL              */
bool sv_is_empty(string_view sv);         /**< len == 0                  */
char sv_at(string_view sv, size_t i);     /**< bounds-checked element    */
char sv_front(string_view sv);            /**< first character           */
char sv_back(string_view sv);             /**< last character            */

/* -----------------------------------------------------------------------
 * Comparison
 * ----------------------------------------------------------------------- */

bool sv_equal(string_view a, string_view b);
bool sv_equal_cstr(string_view sv, const char *cstr);
int  sv_compare(string_view a, string_view b);  /**< <0 / 0 / >0 */
bool sv_starts_with(string_view sv, string_view prefix);
bool sv_ends_with(string_view sv, string_view suffix);
bool sv_contains(string_view sv, string_view needle);

/* -----------------------------------------------------------------------
 * Slicing  (all O(1), no allocation)
 * ----------------------------------------------------------------------- */

/** [start, start+len), clamps len at boundary. */
string_view sv_substr(string_view sv, size_t start, size_t len);

/** [start, end) — half-open interval. */
string_view sv_slice(string_view sv, size_t start, size_t end);

string_view sv_remove_prefix(string_view sv, size_t n);
string_view sv_remove_suffix(string_view sv, size_t n);
string_view sv_trim_left(string_view sv);
string_view sv_trim_right(string_view sv);
string_view sv_trim(string_view sv);

/* -----------------------------------------------------------------------
 * Search
 * ----------------------------------------------------------------------- */

size_t sv_find_char(string_view sv, char c);
size_t sv_find(string_view sv, string_view needle);
size_t sv_rfind_char(string_view sv, char c);
size_t sv_rfind(string_view sv, string_view needle);

/* -----------------------------------------------------------------------
 * Split
 * ----------------------------------------------------------------------- */

/**
 * Split sv at the first occurrence of delim.
 * *left  = part before delim (whole sv if not found).
 * *right = part after  delim (empty if not found).
 * Returns true if delim was found.
 */
bool sv_split_on(string_view sv, char delim,
                 string_view *left, string_view *right);

/**
 * Iterator-style tokeniser — mutates *rest on each call.
 *
 *   string_view rest = SV("a,b,c");
 *   string_view tok;
 *   while (sv_next_token(&rest, ',', &tok)) { ... }
 *
 * Trailing delimiter emits a final empty token.
 * Returns false (and leaves *token unchanged) when exhausted.
 * Sentinel: rest.data is set to NULL when finished.
 */
bool sv_next_token(string_view *rest, char delim, string_view *token);

/* -----------------------------------------------------------------------
 * Output
 * ----------------------------------------------------------------------- */

/**
 * Copy sv into buf, NUL-terminate, truncate if necessary.
 * Returns buf.  buflen must be >= 1.
 */
char *sv_to_cstr(string_view sv, char *buf, size_t buflen);

#endif /* STRING_VIEW_H */
