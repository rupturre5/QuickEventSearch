// A small regular-expression engine (regex.c).
#pragma once
#include "qes.h"

typedef struct Regex Regex;
// NULL on a bad pattern (message in err, starting "Bad regex: ").
Regex *regex_compile(const wchar_t *pattern, bool icase, wchar_t *err, int errcap);
bool regex_match(const Regex *re, const wchar_t *s, int n);   // a match anywhere in s
void regex_free(Regex *re);
// A search's budget (all its texts together): exhausted means the pattern was too costly and matches after it failed.
bool regex_exhausted(const Regex *re);
void regex_reset(Regex *re);
// For each alternative at the top (a|b|c: three; most patterns: one), the longest run of plain characters it must
// contain, lowercased when the regex ignores case (then ASCII only): a text with none of them cannot match. Returns how
// many (written to out[k], each at most 63 characters), or 0 when one alternative has no such run of 2 characters or
// more, or there are more than max alternatives.
int regex_literals(const Regex *re, wchar_t (*out)[64], int max);
