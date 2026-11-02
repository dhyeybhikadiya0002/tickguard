/* A tiny test helper. Each test file is its own program. */
#ifndef TG_CHECK_H
#define TG_CHECK_H

#include <stdio.h>
#include <stdlib.h>

static int tg_checks, tg_failures;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        tg_checks++;                                                                                                   \
        if (!(cond)) {                                                                                                 \
            tg_failures++;                                                                                             \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                          \
        }                                                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        long long va_ = (long long)(a), vb_ = (long long)(b);                                                          \
        tg_checks++;                                                                                                   \
        if (va_ != vb_) {                                                                                              \
            tg_failures++;                                                                                             \
            fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va_, vb_);          \
        }                                                                                                              \
    } while (0)

#define RUN(fn)                                                                                                        \
    do {                                                                                                               \
        int before_ = tg_failures;                                                                                     \
        fn();                                                                                                          \
        printf("%s %s\n", tg_failures == before_ ? "  ok  " : "  FAIL", #fn);                                          \
    } while (0)

#define DONE(name)                                                                                                     \
    do {                                                                                                               \
        printf("%s: %d checks, %d failures\n", name, tg_checks, tg_failures);                                          \
        return tg_failures ? 1 : 0;                                                                                    \
    } while (0)

#endif
