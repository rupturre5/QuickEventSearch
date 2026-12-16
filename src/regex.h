// A small regular-expression engine (regex.c).
#pragma once
#include "qes.h"

typedef struct Regex Regex;
// NULL on a bad pattern (message in err, starting "Bad regex: ").
Regex *regex_compile(const wchar_t *pattern, bool icase, wchar_t *err, int errcap);
bool regex_match(const Regex *re, const wchar_t *s, int n);   // a match anywhere in s
void regex_free(Regex *re);
