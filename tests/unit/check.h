/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TEST_CHECK_H
#define MCF_TEST_CHECK_H
#include <stdio.h>
static int failures;
#define CHECK(x) \
    ((x) ? (void)0 : (void)(failures++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
#define FINISH() return (puts(failures ? "FAILED" : "passed"), failures != 0)
#endif
