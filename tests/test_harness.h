#ifndef TEST_HARNESS_H
#define TEST_HARNESS_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run = 0;

#define TEST_FAIL_MSG(fmt, ...)                                            \
  do {                                                                     \
    fprintf(stderr, "FAIL %s:%d: " fmt "\n", __FILE__, __LINE__,           \
            ##__VA_ARGS__);                                                \
    exit(1);                                                               \
  } while (0)

#define TEST_ASSERT(cond)                                                  \
  do {                                                                     \
    if (!(cond)) {                                                         \
      TEST_FAIL_MSG("Assertion failed: %s", #cond);                        \
    }                                                                      \
  } while (0)

#define TEST_ASSERT_EQ_INT(actual, expected)                               \
  do {                                                                     \
    long long _a = (long long)(actual);                                    \
    long long _e = (long long)(expected);                                  \
    if (_a != _e) {                                                        \
      TEST_FAIL_MSG("Expected %s == %lld, got %lld", #actual, _e, _a);     \
    }                                                                      \
  } while (0)

#define TEST_ASSERT_NEAR(actual, expected, tol)                            \
  do {                                                                     \
    double _a = (double)(actual);                                          \
    double _e = (double)(expected);                                        \
    double _t = (double)(tol);                                             \
    if (!isfinite(_a) || fabs(_a - _e) > _t) {                             \
      TEST_FAIL_MSG("Expected %s ~= %.12g (+/- %.3g), got %.12g", #actual, \
                    _e, _t, _a);                                           \
    }                                                                      \
  } while (0)

#define TEST_ASSERT_STR_EQ(actual, expected)                               \
  do {                                                                     \
    const char *_a = (actual);                                             \
    const char *_e = (expected);                                           \
    if (_a == NULL || _e == NULL || strcmp(_a, _e) != 0) {                 \
      TEST_FAIL_MSG("Expected \"%s\", got \"%s\"",                         \
                    _e ? _e : "(null)", _a ? _a : "(null)");               \
    }                                                                      \
  } while (0)

#define RUN_TEST(fn)                                                       \
  do {                                                                     \
    fn();                                                                  \
    g_tests_run++;                                                         \
  } while (0)

#define TEST_MAIN_END(suite_name)                                          \
  do {                                                                     \
    printf("PASS [%s]: %d/%d tests succeeded.\n", (suite_name),            \
           g_tests_run, g_tests_run);                                      \
    return 0;                                                              \
  } while (0)

#endif  // TEST_HARNESS_H
