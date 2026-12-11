/*
** Strict parsing for pidkiln.conf and web preferences - plain C++, no Arduino.
** Anything that doesn't parse is REJECTED (caller keeps the previous value and logs it) instead of becoming 0,
** which silently disabled checks (e.g. "Thermal_Runaway = twenty" -> 0 = off).
*/
#ifndef KILN_CONFIG_H
#define KILN_CONFIG_H

#include <stddef.h>

// Split "Key = value   # comment" into trimmed key and value. A comment starts at '#' at the line start or after
// whitespace, so a '#' inside a value (a password) is kept. False for comments, blank lines, no '=', an empty key
// or value, or a key/value that doesn't fit its buffer (never truncated silently).
bool split_conf_line(const char *line, char *key, size_t key_len, char *val, size_t val_len);

// Whole string must be an optional sign + digits (int, |n| <= 2^31-1) / digits with at most one '.' (float).
bool parse_int_strict(const char *s, long *out);
bool parse_float_strict(const char *s, double *out);

// "YYYY-MM-DD" (or . : separators), year 1970..2099 / "HH:MM:SS" - exact format, ranges checked
bool parse_date(const char *s, int *y, int *m, int *d);
bool parse_time(const char *s, int *h, int *mi, int *sec);

#endif
