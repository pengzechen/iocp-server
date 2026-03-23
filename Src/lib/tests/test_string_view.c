/*
 * test_string_view.c  —  one test suite per public interface
 *
 * Build:
 *   gcc -std=c11 -Wall -Wextra -g -o test_string_view string_view.c test_string_view.c
 * Run:
 *   ./test_string_view
 */

#include "string_view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -----------------------------------------------------------------------
 * Minimal test framework
 * ----------------------------------------------------------------------- */

static int g_pass  = 0;
static int g_fail  = 0;
static int g_suite = 0;  /* failures inside current suite */

#define SUITE_BEGIN(name)                                   \
    do {                                                    \
        g_suite = g_fail;                                   \
        printf("%-35s", "[" name "]");                      \
    } while (0)

#define SUITE_END()                                         \
    do {                                                    \
        if (g_fail == g_suite) printf("OK\n");              \
        else                   printf("\n");                \
    } while (0)

#define CHECK(expr)                                         \
    do {                                                    \
        if (expr) {                                         \
            g_pass++;                                       \
        } else {                                            \
            g_fail++;                                       \
            printf("\n  FAIL  line %-4d  %s", __LINE__, #expr); \
        }                                                   \
    } while (0)

/* -----------------------------------------------------------------------
 * Test suites
 * ----------------------------------------------------------------------- */

/* --- sv_from_cstr ---------------------------------------------------- */
static void test_sv_from_cstr(void)
{
    SUITE_BEGIN("sv_from_cstr");

    string_view sv = sv_from_cstr("hello");
    CHECK(sv.len  == 5);
    CHECK(sv.data != NULL);
    CHECK(sv.data[0] == 'h');

    string_view empty = sv_from_cstr("");
    CHECK(empty.len == 0);
    CHECK(empty.data != NULL);

    SUITE_END();
}

/* --- sv_from_parts --------------------------------------------------- */
static void test_sv_from_parts(void)
{
    SUITE_BEGIN("sv_from_parts");

    const char *buf = "abcdef";
    string_view sv = sv_from_parts(buf, 3);
    CHECK(sv.len  == 3);
    CHECK(sv.data == buf);
    CHECK(sv.data[0] == 'a');
    CHECK(sv.data[2] == 'c');

    string_view null_ok = sv_from_parts(NULL, 0);
    CHECK(null_ok.data == NULL);
    CHECK(null_ok.len  == 0);

    SUITE_END();
}

/* --- SV() macro ------------------------------------------------------- */
static void test_SV_macro(void)
{
    SUITE_BEGIN("SV() macro");

    string_view sv = SV("world");
    CHECK(sv.len  == 5);
    CHECK(sv.data != NULL);
    CHECK(sv.data[4] == 'd');

    /* SV uses sizeof, so embedded NUL bytes ARE counted.
     * sv_from_cstr("abc\0hidden") would give len=3 (stops at \0),
     * but SV("abc\0hidden") gives len=10 (sizeof - 1). */
    string_view lit = SV("abc\0hidden");   /* len == 10 */
    CHECK(lit.len == 10);

    SUITE_END();
}

/* --- sv_is_null / sv_is_empty ---------------------------------------- */
static void test_is_null_empty(void)
{
    SUITE_BEGIN("sv_is_null / sv_is_empty");

    CHECK( sv_is_null(SV_NULL));
    CHECK(!sv_is_null(SV_EMPTY));
    CHECK(!sv_is_null(SV("x")));

    CHECK( sv_is_empty(SV_NULL));   /* len == 0 even for null */
    CHECK( sv_is_empty(SV_EMPTY));
    CHECK(!sv_is_empty(SV("x")));

    SUITE_END();
}

/* --- sv_at / sv_front / sv_back -------------------------------------- */
static void test_element_access(void)
{
    SUITE_BEGIN("sv_at / sv_front / sv_back");

    string_view sv = SV("hello");
    CHECK(sv_at(sv, 0) == 'h');
    CHECK(sv_at(sv, 4) == 'o');
    CHECK(sv_front(sv) == 'h');
    CHECK(sv_back(sv)  == 'o');

    string_view one = SV("x");
    CHECK(sv_front(one) == 'x');
    CHECK(sv_back(one)  == 'x');

    SUITE_END();
}

/* --- sv_equal / sv_equal_cstr ---------------------------------------- */
static void test_sv_equal(void)
{
    SUITE_BEGIN("sv_equal / sv_equal_cstr");

    string_view a = SV("abc");
    string_view b = SV("abc");
    string_view c = SV("abcd");
    string_view d = SV("xyz");

    CHECK( sv_equal(a, b));
    CHECK(!sv_equal(a, c));
    CHECK(!sv_equal(a, d));
    CHECK( sv_equal(SV_EMPTY, SV_EMPTY));
    CHECK(!sv_equal(SV("a"),  SV_EMPTY));

    CHECK( sv_equal_cstr(a, "abc"));
    CHECK(!sv_equal_cstr(a, "ab"));
    CHECK(!sv_equal_cstr(a, "abcd"));

    SUITE_END();
}

/* --- sv_compare ------------------------------------------------------ */
static void test_sv_compare(void)
{
    SUITE_BEGIN("sv_compare");

    string_view abc  = SV("abc");
    string_view abc2 = SV("abc");
    string_view abd  = SV("abd");
    string_view ab   = SV("ab");

    CHECK(sv_compare(abc, abc2) == 0);
    CHECK(sv_compare(abc, abd)   < 0);   /* c < d */
    CHECK(sv_compare(abd, abc)   > 0);
    CHECK(sv_compare(abc, ab)    > 0);   /* "abc" > "ab" (longer) */
    CHECK(sv_compare(ab,  abc)   < 0);

    SUITE_END();
}

/* --- sv_starts_with / sv_ends_with / sv_contains -------------------- */
static void test_starts_ends_contains(void)
{
    SUITE_BEGIN("starts_with/ends_with/contains");

    string_view sv = SV("hello world");

    CHECK( sv_starts_with(sv, SV("hello")));
    CHECK(!sv_starts_with(sv, SV("world")));
    CHECK( sv_starts_with(sv, SV("")));        /* empty prefix always true */
    CHECK( sv_starts_with(sv, sv));            /* self */

    CHECK( sv_ends_with(sv, SV("world")));
    CHECK(!sv_ends_with(sv, SV("hello")));
    CHECK( sv_ends_with(sv, SV("")));          /* empty suffix always true */

    CHECK( sv_contains(sv, SV("lo wo")));
    CHECK( sv_contains(sv, SV("")));           /* empty needle always found */
    CHECK(!sv_contains(sv, SV("xyz")));
    CHECK(!sv_contains(SV("ab"), SV("abc")));  /* needle longer than haystack */

    SUITE_END();
}

/* --- sv_substr ------------------------------------------------------- */
static void test_sv_substr(void)
{
    SUITE_BEGIN("sv_substr");

    string_view sv = SV("hello world");

    CHECK(sv_equal(sv_substr(sv, 6, 5), SV("world")));
    CHECK(sv_equal(sv_substr(sv, 0, 5), SV("hello")));
    CHECK(sv_equal(sv_substr(sv, 5, 1), SV(" ")));

    /* start at end => empty */
    CHECK(sv_is_empty(sv_substr(sv, 11, 0)));

    /* len clamped to boundary */
    CHECK(sv_equal(sv_substr(sv, 8, 100), SV("rld")));

    SUITE_END();
}

/* --- sv_slice -------------------------------------------------------- */
static void test_sv_slice(void)
{
    SUITE_BEGIN("sv_slice");

    string_view sv = SV("hello world");

    CHECK(sv_equal(sv_slice(sv, 0,  5), SV("hello")));
    CHECK(sv_equal(sv_slice(sv, 6, 11), SV("world")));
    CHECK(sv_equal(sv_slice(sv, 3,  3), SV_EMPTY));  /* empty slice */
    CHECK(sv_equal(sv_slice(sv, 0, 11), sv));         /* full slice */

    SUITE_END();
}

/* --- sv_remove_prefix / sv_remove_suffix ----------------------------- */
static void test_remove_prefix_suffix(void)
{
    SUITE_BEGIN("sv_remove_prefix/suffix");

    string_view sv = SV("hello world");

    CHECK(sv_equal(sv_remove_prefix(sv, 6), SV("world")));
    CHECK(sv_equal(sv_remove_prefix(sv, 0), sv));
    CHECK(sv_is_empty(sv_remove_prefix(sv, 11)));

    CHECK(sv_equal(sv_remove_suffix(sv, 6), SV("hello")));
    CHECK(sv_equal(sv_remove_suffix(sv, 0), sv));
    CHECK(sv_is_empty(sv_remove_suffix(sv, 11)));

    SUITE_END();
}

/* --- sv_trim_left / sv_trim_right / sv_trim -------------------------- */
static void test_trim(void)
{
    SUITE_BEGIN("sv_trim_left/right/trim");

    string_view padded = SV("  hello  ");

    CHECK(sv_equal(sv_trim_left(padded),  SV("hello  ")));
    CHECK(sv_equal(sv_trim_right(padded), SV("  hello")));
    CHECK(sv_equal(sv_trim(padded),       SV("hello")));

    /* All whitespace */
    CHECK(sv_is_empty(sv_trim(SV("   \t\n"))));

    /* Already trimmed */
    CHECK(sv_equal(sv_trim(SV("hi")), SV("hi")));

    /* Mixed whitespace chars */
    CHECK(sv_equal(sv_trim(SV("\t\r\n text \r\n")), SV("text")));

    /* Empty input */
    CHECK(sv_is_empty(sv_trim(SV_EMPTY)));

    SUITE_END();
}

/* --- sv_find_char / sv_rfind_char ------------------------------------ */
static void test_find_char(void)
{
    SUITE_BEGIN("sv_find_char / sv_rfind_char");

    string_view sv = SV("hello world");

    /* find first */
    CHECK(sv_find_char(sv, 'h') == 0);
    CHECK(sv_find_char(sv, 'o') == 4);
    CHECK(sv_find_char(sv, ' ') == 5);
    CHECK(sv_find_char(sv, 'z') == SV_NPOS);

    /* find last */
    CHECK(sv_rfind_char(sv, 'l') == 9);
    CHECK(sv_rfind_char(sv, 'o') == 7);
    CHECK(sv_rfind_char(sv, 'h') == 0);
    CHECK(sv_rfind_char(sv, 'z') == SV_NPOS);

    /* empty view */
    CHECK(sv_find_char(SV_EMPTY, 'a')  == SV_NPOS);
    CHECK(sv_rfind_char(SV_EMPTY, 'a') == SV_NPOS);

    SUITE_END();
}

/* --- sv_find / sv_rfind --------------------------------------------- */
static void test_find(void)
{
    SUITE_BEGIN("sv_find / sv_rfind");

    string_view sv = SV("abcabcabc");

    CHECK(sv_find(sv, SV("abc"))  == 0);
    CHECK(sv_find(sv, SV("cab"))  == 2);
    CHECK(sv_find(sv, SV("xyz"))  == SV_NPOS);
    CHECK(sv_find(sv, SV(""))     == 0);             /* empty needle */
    CHECK(sv_find(sv, SV("abcabcabcd")) == SV_NPOS); /* needle longer */

    CHECK(sv_rfind(sv, SV("abc")) == 6);
    CHECK(sv_rfind(sv, SV("xyz")) == SV_NPOS);
    CHECK(sv_rfind(sv, SV(""))    == sv.len);        /* empty needle */

    /* single-char needle */
    CHECK(sv_find(sv,  SV("b")) == 1);
    CHECK(sv_rfind(sv, SV("b")) == 7);

    SUITE_END();
}

/* --- sv_split_on ----------------------------------------------------- */
static void test_split_on(void)
{
    SUITE_BEGIN("sv_split_on");

    string_view left, right;

    /* delimiter found */
    CHECK(sv_split_on(SV("key=value"), '=', &left, &right));
    CHECK(sv_equal(left,  SV("key")));
    CHECK(sv_equal(right, SV("value")));

    /* delimiter not found */
    CHECK(!sv_split_on(SV("nodot"), '.', &left, &right));
    CHECK(sv_equal(left,  SV("nodot")));
    CHECK(sv_is_empty(right));

    /* delimiter at start */
    CHECK(sv_split_on(SV("=val"), '=', &left, &right));
    CHECK(sv_is_empty(left));
    CHECK(sv_equal(right, SV("val")));

    /* delimiter at end */
    CHECK(sv_split_on(SV("key="), '=', &left, &right));
    CHECK(sv_equal(left, SV("key")));
    CHECK(sv_is_empty(right));

    /* multiple delimiters — splits at first only */
    CHECK(sv_split_on(SV("a=b=c"), '=', &left, &right));
    CHECK(sv_equal(left,  SV("a")));
    CHECK(sv_equal(right, SV("b=c")));

    /* NULL out-params are safe to pass */
    CHECK(sv_split_on(SV("x=y"), '=', NULL, NULL));

    SUITE_END();
}

/* --- sv_next_token --------------------------------------------------- */
static void test_next_token(void)
{
    SUITE_BEGIN("sv_next_token");

    string_view rest, tok;

    /* basic iteration */
    rest = SV("a,bb,ccc");
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("a")));
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("bb")));
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("ccc")));
    CHECK(!sv_next_token(&rest, ',', &tok));   /* exhausted */

    /* single token, no delimiter */
    rest = SV("only");
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("only")));
    CHECK(!sv_next_token(&rest, ',', &tok));

    /* trailing delimiter emits empty token */
    rest = SV("a,");
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("a")));
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_is_empty(tok));
    CHECK(!sv_next_token(&rest, ',', &tok));

    /* consecutive delimiters produce empty tokens */
    rest = SV("a,,b");
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("a")));
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_is_empty(tok));
    CHECK(sv_next_token(&rest, ',', &tok));
    CHECK(sv_equal(tok, SV("b")));
    CHECK(!sv_next_token(&rest, ',', &tok));

    /* already exhausted (data == NULL) */
    rest = SV_NULL;
    CHECK(!sv_next_token(&rest, ',', &tok));

    SUITE_END();
}

/* --- sv_to_cstr ------------------------------------------------------ */
static void test_sv_to_cstr(void)
{
    SUITE_BEGIN("sv_to_cstr");

    char buf[32];

    sv_to_cstr(SV("hello"), buf, sizeof(buf));
    CHECK(strcmp(buf, "hello") == 0);

    /* view not NUL-terminated in source — still works */
    const char raw[] = { 'h', 'i', '!' };
    sv_to_cstr(sv_from_parts(raw, 3), buf, sizeof(buf));
    CHECK(strcmp(buf, "hi!") == 0);

    /* truncation: buflen - 1 chars copied */
    sv_to_cstr(SV("abcde"), buf, 4);
    CHECK(strcmp(buf, "abc") == 0);
    CHECK(buf[3] == '\0');

    /* empty view */
    sv_to_cstr(SV_EMPTY, buf, sizeof(buf));
    CHECK(buf[0] == '\0');

    SUITE_END();
}

/* --- SV_FMT / SV_ARG macros ----------------------------------------- */
static void test_fmt_macros(void)
{
    SUITE_BEGIN("SV_FMT / SV_ARG macros");

    char out[64];
    string_view sv = SV("world");
    int n = snprintf(out, sizeof(out), "hello " SV_FMT "!", SV_ARG(sv));
    CHECK(n == 12);   /* "hello world!" = 12 chars */
    CHECK(strcmp(out, "hello world!") == 0);

    SUITE_END();
}

/* -----------------------------------------------------------------------
 * Main
 * ----------------------------------------------------------------------- */

int main(void)
{
    printf("====================================\n");
    printf("  string_view test suite\n");
    printf("====================================\n");

    test_sv_from_cstr();
    test_sv_from_parts();
    test_SV_macro();
    test_is_null_empty();
    test_element_access();
    test_sv_equal();
    test_sv_compare();
    test_starts_ends_contains();
    test_sv_substr();
    test_sv_slice();
    test_remove_prefix_suffix();
    test_trim();
    test_find_char();
    test_find();
    test_split_on();
    test_next_token();
    test_sv_to_cstr();
    test_fmt_macros();

    printf("====================================\n");
    printf("  %d passed,  %d failed\n", g_pass, g_fail);
    printf("====================================\n");

    return g_fail ? EXIT_FAILURE : EXIT_SUCCESS;
}
