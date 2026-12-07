// Host-side regression tests for pico-json-reader.
//
// Standalone build that does not require the Pico SDK (the library is
// portable C). See test/CMakeLists.txt for build instructions.
//
// The tests below are ported from example/main.c (which runs on a Pico
// only), plus regression tests for the issues recorded in APPENDIX.md:
//   A.1 json_key_strcmp leak          -> test_key_lookup_leak
//   A.2 dot-path segment mis-slicing  -> test_json_get_key_dot, test_deep_dot_path
//   A.3 O(n^2) index-helper churn     -> test_index_alloc_scaling
//   A.4 oversized-input behavior      -> test_oversized_input_rejected

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico-json-reader.h"

// ---------------------------------------------------------------------------
// Allocation-counting shim (-Wl,--wrap=malloc/calloc/realloc/free)
//
// Counts allocations and tracks live pointers for memory allocated by the
// instrumented objects only (this file + pico-json-reader.c). Allocations
// made inside libc (e.g. strndup) are invisible here by design, and frees
// of such foreign pointers are ignored rather than miscounted, so the
// counters cannot drift. Single-threaded use only.
// ---------------------------------------------------------------------------
#ifdef JSON_TESTS_MALLOC_COUNT

void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void __real_free(void *);

static long g_alloc_calls = 0; // cumulative successful malloc/calloc/realloc
static void **g_live = NULL;   // live pointers allocated by instrumented code
static long g_live_count = 0;
static long g_live_cap = 0;

static void track_add(void *p) {
  if (g_live_count == g_live_cap) {
    long cap = g_live_cap ? g_live_cap * 2 : 64;
    // NB: call the real realloc directly so the shim never counts itself.
    void **tmp = __real_realloc(g_live, sizeof(void *) * (size_t)cap);
    if (!tmp) {
      fprintf(stderr, "test shim: out of memory\n");
      abort();
    }
    g_live = tmp;
    g_live_cap = cap;
  }
  g_live[g_live_count++] = p;
}

static void track_remove(void *p) {
  for (long i = 0; i < g_live_count; i++) {
    if (g_live[i] == p) {
      g_live[i] = g_live[--g_live_count];
      return;
    }
  }
  // p was not allocated by instrumented code (e.g. a strndup result freed
  // by the library); nothing to undo.
}

void *__wrap_malloc(size_t size) {
  void *p = __real_malloc(size);
  if (p) { g_alloc_calls++; track_add(p); }
  return p;
}

void *__wrap_calloc(size_t n, size_t size) {
  void *p = __real_calloc(n, size);
  if (p) { g_alloc_calls++; track_add(p); }
  return p;
}

void *__wrap_realloc(void *old, size_t size) {
  // NB: realloc(ptr, 0) is not used anywhere in the library or these tests.
  void *p = __real_realloc(old, size);
  if (p) { g_alloc_calls++; track_remove(old); track_add(p); }
  return p;
}

void __wrap_free(void *p) {
  if (p) track_remove(p);
  __real_free(p);
}

long json_test_alloc_calls(void) { return g_alloc_calls; }
long json_test_live_count(void) { return g_live_count; }

#endif // JSON_TESTS_MALLOC_COUNT

// ---------------------------------------------------------------------------
// Test scaffolding
// ---------------------------------------------------------------------------
static int tests_run = 0;
static int tests_failed = 0;

#define RUN_TEST(expr) \
  do { \
    tests_run++; \
    printf("-- %s\n", #expr); \
    if ((expr) != 0) tests_failed++; \
  } while (0)

// ---------------------------------------------------------------------------
// Test data (example/main.c's TEST_JSON extended with a three-level nesting
// for dot-path coverage, per APPENDIX.md A.2)
// ---------------------------------------------------------------------------
#define TEST_JSON_TOKEN_COUNT 33
#define TEST_JSON "" \
  "{\n" \
  "  \"first\": 11,\n" \
  "  \"test\": \"value\",\n" \
  "  \"sub\": {\n" \
  "    \"index\": 23,\n" \
  "    \"title\": \"blah\"\n" \
  "  },\n" \
  "  \"array\": [1,2,3],\n" \
  "  \"bool\": true,\n" \
  "  \"float\": 1.23,\n" \
  "  \"end\": [3,2,1],\n" \
  "  \"deep\": {\n" \
  "    \"a\": {\n" \
  "      \"b\": {\n" \
  "        \"c\": \"val\"\n" \
  "      }\n" \
  "    }\n" \
  "  }\n" \
  "}"
#define TEST1_KEY "test"
#define TEST1_VALUE "value"
#define TEST2_KEY "sub.title"
#define TEST2_VALUE "blah"
#define TEST3_KEY "first"
#define TEST3_VALUE 11
#define TEST4_KEY "sub.index"
#define TEST4_VALUE 23
#define TEST5_KEY "array"
#define TEST5_INDEX 11
#define TEST6_KEY "sub.title"
#define TEST6_INDEX 9
#define TEST7_KEY "array"
#define TEST7_INDEX 11
#define TEST8_COUNT 8
#define TEST9_START 6
#define TEST9_COUNT 2
#define TEST10_INDEX 12
#define TEST10_COUNT 3
#define TEST11_KEY "float"
#define TEST11_VALUE 1.23
#define TEST12_KEY "bool"
#define TEST12_VALUE true
#define TEST13_KEY "deep.a.b.c"
#define TEST13_VALUE "val"
#define TEST14_KEY "deep.a.b.z" // leaf does not exist

const char *JSON = TEST_JSON;

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

// Build {"k0":0,"k1":1,...,"kN-1":N-1} for the leak / churn regression tests.
static char *make_many_key_json(int key_count) {
  size_t cap = (size_t)key_count * 24 + 64;
  char *doc = (char *)malloc(cap);
  if (!doc) return NULL;
  size_t len = (size_t)snprintf(doc, cap, "{");
  for (int i = 0; i < key_count; i++) {
    len += (size_t)snprintf(doc + len, cap - len, "%s\"k%d\":%d",
                            i ? "," : "", i, i);
  }
  snprintf(doc + len, cap - len, "}");
  return doc;
}

// ---------------------------------------------------------------------------
// Tests ported from example/main.c
// ---------------------------------------------------------------------------
static int test_json_length(char *json) {
  if (json_length(json) != (int)strlen(json)) return -1;
  if (json_length("{}") != 2) return -1;
  if (json_length("") != 0) return -1;
  if (json_length(NULL) != -1) return -1;
  return 0;
}

static int test_json_token_count(jsmn_parser *parser, char *json) {
  if (json_token_count(parser, json) != TEST_JSON_TOKEN_COUNT) return -1;
  if (json_token_count(parser, "{}") != 1) return -1;
  if (json_token_count(parser, "") != 0) return -1;
  if (json_token_count(parser, NULL) != 0) return -1;
  return 0;
}

static int test_json_parse_tokens(jsmn_parser *parser, char *json) {
  jsmntok_t *tokens = NULL;
  int count = json_parse_tokens(parser, json, &tokens);
  if (count != TEST_JSON_TOKEN_COUNT) {
    printf("Expected %d tokens, got %d (%s)\n",
           TEST_JSON_TOKEN_COUNT, count, json_error_string(count));
    return -1;
  }
  free(tokens);
  return 0;
}

static int test_json_get_value_s(jsmntok_t *tokens, char *json) {
  int err;
  char *value = NULL;
  if ((err = json_get_value_s(TEST1_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST1_KEY, json_error_string(err));
    return -1;
  }
  if (strcmp(value, TEST1_VALUE) != 0) {
    printf("Expected value '%s', but got '%s'\n", TEST1_VALUE, value);
    free(value);
    return -1;
  }
  free(value);

  if ((err = json_get_value_s(TEST2_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST2_KEY, json_error_string(err));
    return -1;
  }
  if (strcmp(value, TEST2_VALUE) != 0) {
    printf("Expected value '%s', but got '%s'\n", TEST2_VALUE, value);
    free(value);
    return -1;
  }
  free(value);

  if ((err = json_get_value_s("nokey", &value, json, tokens, 0)) != JSON_ERR_KEY_INVALID) {
    printf("Expected error '%s', but got '%s'\n",
           json_error_string(JSON_ERR_KEY_INVALID), json_error_string(err));
    return -1;
  }

  if ((err = json_get_value_s("nokey.dot", &value, json, tokens, 0)) != JSON_ERR_KEY_INVALID) {
    printf("Expected error '%s', but got '%s'\n",
           json_error_string(JSON_ERR_KEY_INVALID), json_error_string(err));
    return -1;
  }

  return 0;
}

static int test_json_get_value_i(jsmntok_t *tokens, char *json) {
  int err;
  int value = 0;
  if ((err = json_get_value_i(TEST3_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST3_KEY, json_error_string(err));
    return -1;
  }
  if (value != TEST3_VALUE) {
    printf("Expected '%d', but got '%d'\n", TEST3_VALUE, value);
    return -1;
  }

  if ((err = json_get_value_i(TEST4_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST4_KEY, json_error_string(err));
    return -1;
  }
  if (value != TEST4_VALUE) {
    printf("Expected '%d', but got '%d'\n", TEST4_VALUE, value);
    return -1;
  }

  return 0;
}

static int test_json_get_value_d(jsmntok_t *tokens, char *json) {
  int err;
  double value = 0;
  if ((err = json_get_value_d(TEST11_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST11_KEY, json_error_string(err));
    return -1;
  }
  if (value != TEST11_VALUE) {
    printf("Expected '%f', but got '%f'\n", TEST11_VALUE, value);
    return -1;
  }

  return 0;
}

static int test_json_get_value_b(jsmntok_t *tokens, char *json) {
  int err;
  bool value = false;
  if ((err = json_get_value_b(TEST12_KEY, &value, json, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST12_KEY, json_error_string(err));
    return -1;
  }
  if (value != TEST12_VALUE) {
    printf("Expected '%s', but got '%s'\n",
           TEST12_VALUE ? "true" : "false", value ? "true" : "false");
    return -1;
  }

  return 0;
}

static int test_json_key_index(jsmntok_t *tokens, char *json) {
  int result;
  if ((result = json_key_index(tokens, 0, TEST5_KEY, json)) < 0) {
    printf("Key index failed, %s\n", json_error_string(result));
    return -1;
  }

  if ((result = json_key_index(tokens, 0, TEST6_KEY, json)) < 0) {
    printf("Key index failed, %s\n", json_error_string(result));
    return -1;
  }

  return 0;
}

static int test_json_root_key_index(jsmntok_t *tokens, char *json) {
  int index = json_root_key_index(tokens, 0, TEST7_KEY, json);
  if (index < 0) {
    printf("Root key index failed, %s\n", json_error_string(index));
    return -1;
  }
  if (TEST7_INDEX != index) {
    printf("Root key index failed, expected %d but got %d\n", TEST7_INDEX, index);
    return -1;
  }
  return 0;
}

static int test_json_root_object_indicies(jsmntok_t *tokens) {
  int *indicies = NULL;
  int key_count = json_root_object_indicies(tokens, 0, &indicies);
  if (key_count < 0) {
    printf("Root object indicies failed, %s\n", json_error_string(key_count));
    return -1;
  }
  if (TEST8_COUNT != key_count) {
    printf("Root object indicies failed, expected %d keys, but got %d\n",
           TEST8_COUNT, key_count);
    free(indicies);
    return -1;
  }
  free(indicies);
  indicies = NULL;

  key_count = json_root_object_indicies(tokens, TEST9_START, &indicies);
  if (key_count < 0) {
    printf("Root object indicies failed, %s\n", json_error_string(key_count));
    return -1;
  }
  if (TEST9_COUNT != key_count) {
    printf("Root object indicies failed, expected %d keys, but got %d\n",
           TEST9_COUNT, key_count);
    free(indicies);
    return -1;
  }
  free(indicies);

  return 0;
}

static int test_json_root_array_indicies(jsmntok_t *tokens) {
  int *indicies = NULL;
  int key_count = json_root_array_indicies(tokens, TEST10_INDEX, &indicies);
  if (key_count < 0) {
    printf("Root array indicies failed, %s\n", json_error_string(key_count));
    return -1;
  }
  if (TEST10_COUNT != key_count) {
    printf("Root array indicies failed, expected %d elements, but got %d\n",
           TEST10_COUNT, key_count);
    free(indicies);
    return -1;
  }
  free(indicies);

  return 0;
}

// ---------------------------------------------------------------------------
// Regression tests for APPENDIX.md
// ---------------------------------------------------------------------------

// A.1 support: json_key_strcmp semantics (match / no-match).
static int test_key_strcmp(void) {
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  if (json_parse_tokens(&parser, (char *)JSON, &tokens) <= 0) {
    printf("Failed to parse the test JSON\n");
    return -1;
  }
  int checked = 0;
  for (int i = 0; i < TEST_JSON_TOKEN_COUNT; i++) {
    jsmntok_t *tok = &tokens[i];
    if (tok->type != JSMN_STRING) continue;
    size_t len = (size_t)(tok->end - tok->start);
    char text[64];
    if (len >= sizeof(text)) continue;
    memcpy(text, JSON + tok->start, len);
    text[len] = '\0';
    if (json_key_strcmp(text, JSON, tok) != JSON_KEY_MATCH) {
      printf("Key '%s' did not match itself\n", text);
      free(tokens);
      return -1;
    }
    // same length, first character differs: must not match
    char wrong[64];
    memcpy(wrong, text, len + 1);
    wrong[0] = (text[0] == 'a') ? 'b' : 'a';
    if (json_key_strcmp(wrong, JSON, tok) != JSON_KEY_NO_MATCH) {
      printf("Key '%s' wrongly matched '%s'\n", text, wrong);
      free(tokens);
      return -1;
    }
    checked++;
  }
  free(tokens);
  if (checked == 0) {
    printf("No string tokens were checked\n");
    return -1;
  }
  return 0;
}

// A.1 regression: every json_key_strcmp call must be allocation-neutral.
// Looks up keys in a generated ~1000-key document (the plausible backup
// payload size from APPENDIX.md) and asserts zero net live allocations
// across the lookup window, and zero leftovers after cleanup.
static int test_key_lookup_leak(void) {
#ifndef JSON_TESTS_MALLOC_COUNT
  printf("(skipped: built without malloc counting)\n");
  return 0;
#else
  const int KEY_COUNT = 1000;
  char *doc = make_many_key_json(KEY_COUNT);
  if (!doc) return -1;
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  if (json_parse_tokens(&parser, doc, &tokens) <= 0) {
    printf("Failed to parse the generated %d-key document\n", KEY_COUNT);
    free(doc);
    return -1;
  }

  long before = json_test_live_count();
  int bad = 0;
  for (int i = 0; i < 50 && !bad; i++) {
    char key[16];
    snprintf(key, sizeof(key), "k%d", i);
    int value = -1;
    if (json_get_value_i(key, &value, doc, tokens, 0) != JSON_ERR_NONE || value != i) {
      printf("Lookup of '%s' failed\n", key);
      bad = 1;
    }
  }
  long leaked = json_test_live_count() - before;

  free(tokens);
  free(doc);
  long leftover = json_test_live_count();

  if (bad) return -1;
  if (leaked != 0) {
    printf("A.1 regression: %ld block(s) leaked during lookups\n", leaked);
    return -1;
  }
  if (leftover != 0) {
    printf("%ld instrumented allocation(s) still live after cleanup\n", leftover);
    return -1;
  }
  return 0;
#endif
}

// A.2 regression: json_get_key_dot must slice every middle segment
// correctly (the old code flipped the sign of start_chr, so "a.b.c"
// at offset 2 returned "b.c" instead of "b").
static int test_json_get_key_dot(void) {
  struct {
    const char *key;
    int start;
    const char *expect;
  } cases[] = {
    {"a.b.c", 0, "a"},
    {"a.b.c", 2, "b"},
    {"a.b.c", 4, "c"},
    {"sub.title", 0, "sub"},
    {"sub.title", 4, "title"},
    {"a.b", 0, "a"},
    {"a.b", 2, "b"},
    {"simple", 0, "simple"},
  };
  int rc = 0;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char *got = json_get_key_dot(cases[i].key, cases[i].start);
    if (!got) {
      printf("json_get_key_dot(\"%s\", %d) returned NULL\n",
             cases[i].key, cases[i].start);
      rc = -1;
      continue;
    }
    if (strcmp(got, cases[i].expect) != 0) {
      printf("json_get_key_dot(\"%s\", %d) = \"%s\", expected \"%s\"\n",
             cases[i].key, cases[i].start, got, cases[i].expect);
      rc = -1;
    }
    free(got);
  }
  return rc;
}

// A.2 regression: dot paths with three or more segments must resolve;
// paths with a missing segment must fail with JSON_ERR_KEY_INVALID
// rather than return a wrong value.
static int test_deep_dot_path(void) {
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  if (json_parse_tokens(&parser, (char *)JSON, &tokens) <= 0) {
    printf("Failed to parse the test JSON\n");
    return -1;
  }
  int rc = 0;
  int err;
  char *value = NULL;

  if ((err = json_get_value_s(TEST13_KEY, &value, (char *)JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Get value %s failed, %s\n", TEST13_KEY, json_error_string(err));
    rc = -1;
  }
  else if (strcmp(value, TEST13_VALUE) != 0) {
    printf("Expected '%s', but got '%s'\n", TEST13_VALUE, value);
    rc = -1;
  }
  free(value);
  value = NULL;

  if ((err = json_get_value_s(TEST14_KEY, &value, (char *)JSON, tokens, 0)) != JSON_ERR_KEY_INVALID) {
    printf("Expected error '%s' for %s, but got '%s'\n",
           json_error_string(JSON_ERR_KEY_INVALID), TEST14_KEY, json_error_string(err));
    rc = -1;
  }

  if ((err = json_get_value_s("deep.x.y", &value, (char *)JSON, tokens, 0)) != JSON_ERR_KEY_INVALID) {
    printf("Expected error '%s' for deep.x.y, but got '%s'\n",
           json_error_string(JSON_ERR_KEY_INVALID), json_error_string(err));
    rc = -1;
  }

  if (json_key_index(tokens, 0, (char *)TEST13_KEY, (char *)JSON) < 0) {
    printf("json_key_index failed for %s\n", TEST13_KEY);
    rc = -1;
  }

  free(tokens);
  return rc;
}

// A.3 regression: the index helpers must not reallocate one element at a
// time. Look up every key of a generated ~100-key object: the old
// per-element code costs O(keys) allocations per lookup (~10,000 total
// here), capacity-doubling costs O(log keys) per lookup (~600).
static int test_index_alloc_scaling(void) {
#ifndef JSON_TESTS_MALLOC_COUNT
  printf("(skipped: built without malloc counting)\n");
  return 0;
#else
  const int KEY_COUNT = 100;
  char *doc = make_many_key_json(KEY_COUNT);
  if (!doc) return -1;
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  if (json_parse_tokens(&parser, doc, &tokens) <= 0) {
    printf("Failed to parse the generated %d-key document\n", KEY_COUNT);
    free(doc);
    return -1;
  }

  long before = json_test_alloc_calls();
  int bad = 0;
  for (int i = 0; i < KEY_COUNT && !bad; i++) {
    char key[16];
    snprintf(key, sizeof(key), "k%d", i);
    int index = json_root_key_index(tokens, 0, key, doc);
    if (index < 0) {
      printf("Root key lookup of '%s' failed\n", key);
      bad = 1;
      break;
    }
    // the returned token must be the matching string key
    jsmntok_t *tok = &tokens[index];
    if (tok->type != JSMN_STRING ||
        (int)strlen(key) != tok->end - tok->start ||
        strncmp(doc + tok->start, key, tok->end - tok->start) != 0) {
      printf("Root key lookup of '%s' returned wrong token %d\n", key, index);
      bad = 1;
      break;
    }
  }
  long calls = json_test_alloc_calls() - before;

  free(tokens);
  free(doc);

  if (bad) return -1;
  long bound = (long)KEY_COUNT * 10; // old code: KEY_COUNT * KEY_COUNT
  if (calls > bound) {
    printf("A.3 regression: %ld allocations for %d lookups (bound %ld)\n",
           calls, KEY_COUNT, bound);
    return -1;
  }
  return 0;
#endif
}

// A.4 regression: input larger than MAX_JSON_INPUT_LENGTH (overridden to
// 64 KB in the test build) must be rejected loudly with JSON_ERR_INVALID
// instead of failing via the capped token count / full-strlen mismatch.
static int test_oversized_input_rejected(void) {
  // ~91 KB of generated JSON, well past the 64 KB cap
  char *doc = make_many_key_json(7000);
  if (!doc) return -1;
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  int err = json_parse_tokens(&parser, doc, &tokens);
  free(doc);
  if (err != JSON_ERR_INVALID) {
    printf("Oversized input returned %d (%s), expected %d (%s)\n",
           err, json_error_string(err),
           JSON_ERR_INVALID, json_error_string(JSON_ERR_INVALID));
    return -1;
  }
  return 0;
}

// json_key_index must honor its start_token parameter: the search has to
// be scoped to the object at start_token, not restarted from token 0.
// (The old code initialized key_dot_index to 0 and ignored start_token -
// gcc flagged it as an unused parameter.)
static int test_key_index_start_token(void) {
  jsmn_parser parser;
  jsmntok_t *tokens = NULL;
  if (json_parse_tokens(&parser, (char *)JSON, &tokens) <= 0) {
    printf("Failed to parse the test JSON\n");
    return -1;
  }
  int rc = 0;
  int err;
  char *value = NULL;

  // "sub" (the object at TEST9_START) contains "title" and "index"
  int idx = json_key_index(tokens, TEST9_START, "title", (char *)JSON);
  if (idx != TEST6_INDEX) {
    printf("Scoped lookup of 'title' in sub object: expected token %d, got %d (%s)\n",
           TEST6_INDEX, idx, idx < 0 ? json_error_string(idx) : "match");
    rc = -1;
  }

  // a root-only key must NOT be found when scoped inside "sub"
  idx = json_key_index(tokens, TEST9_START, "first", (char *)JSON);
  if (idx >= 0) {
    printf("Scoped lookup of 'first' in sub object wrongly succeeded (token %d)\n", idx);
    rc = -1;
  }

  // multi-segment path relative to the "deep" object
  int deep_obj = json_key_index(tokens, 0, "deep", (char *)JSON);
  if (deep_obj < 0) {
    printf("Root lookup of 'deep' failed\n");
    rc = -1;
  }
  else {
    deep_obj += 1; // the object token itself
    if (json_key_index(tokens, deep_obj, "a.b.c", (char *)JSON) < 0) {
      printf("Scoped lookup of 'a.b.c' in deep object failed\n");
      rc = -1;
    }
  }

  // end-to-end: the value getters must honor start_token too
  if ((err = json_get_value_s("title", &value, (char *)JSON, tokens, TEST9_START)) != JSON_ERR_NONE) {
    printf("Get value 'title' scoped to sub object failed, %s\n", json_error_string(err));
    rc = -1;
  }
  else if (strcmp(value, TEST2_VALUE) != 0) {
    printf("Expected '%s', but got '%s'\n", TEST2_VALUE, value);
    rc = -1;
  }
  free(value);
  value = NULL;

  int ivalue = 0;
  if ((err = json_get_value_i("index", &ivalue, (char *)JSON, tokens, TEST9_START)) != JSON_ERR_NONE) {
    printf("Get value 'index' scoped to sub object failed, %s\n", json_error_string(err));
    rc = -1;
  }
  else if (ivalue != TEST4_VALUE) {
    printf("Expected %d, but got %d\n", TEST4_VALUE, ivalue);
    rc = -1;
  }

  // out-of-scope keys must fail rather than silently resolve at the root
  err = json_get_value_s("first", &value, (char *)JSON, tokens, TEST9_START);
  if (err != JSON_ERR_KEY_INVALID) {
    printf("Expected error '%s' for out-of-scope 'first', but got '%s'\n",
           json_error_string(JSON_ERR_KEY_INVALID), json_error_string(err));
    rc = -1;
  }
  free(value); // NULL unless the getter wrongly succeeded (and allocated)

  free(tokens);
  return rc;
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
int main(void) {
  printf("Test JSON:\n%s\n\n", JSON);
  printf("Testing pico-json-reader methods...\n");

  jsmn_parser parser;
  jsmntok_t *tokens = NULL;

  if (json_parse_tokens(&parser, (char *)JSON, &tokens) != TEST_JSON_TOKEN_COUNT) {
    printf("json_parse_tokens failed to parse the test JSON\n");
    return 1;
  }

  RUN_TEST(test_json_parse_tokens(&parser, (char *)JSON));
  RUN_TEST(test_json_length((char *)JSON));
  RUN_TEST(test_json_token_count(&parser, (char *)JSON));
  RUN_TEST(test_json_get_value_s(tokens, (char *)JSON));
  RUN_TEST(test_json_get_value_i(tokens, (char *)JSON));
  RUN_TEST(test_json_get_value_d(tokens, (char *)JSON));
  RUN_TEST(test_json_get_value_b(tokens, (char *)JSON));
  RUN_TEST(test_json_key_index(tokens, (char *)JSON));
  RUN_TEST(test_json_root_key_index(tokens, (char *)JSON));
  RUN_TEST(test_json_root_object_indicies(tokens));
  RUN_TEST(test_json_root_array_indicies(tokens));
  free(tokens); // regression tests parse their own documents

  // APPENDIX.md regression tests
  RUN_TEST(test_key_strcmp());
  RUN_TEST(test_key_lookup_leak());
  RUN_TEST(test_json_get_key_dot());
  RUN_TEST(test_deep_dot_path());
  RUN_TEST(test_key_index_start_token());
  RUN_TEST(test_index_alloc_scaling());
  RUN_TEST(test_oversized_input_rejected());

#ifdef JSON_TESTS_MALLOC_COUNT
  // Whole-suite leak check: every instrumented allocation must be freed.
  if (json_test_live_count() != 0) {
    printf("%ld instrumented allocation(s) still live at exit\n",
           json_test_live_count());
    tests_failed++;
  }
#endif

  printf("\n%d tests run, %d failed\n", tests_run, tests_failed);
  return tests_failed ? 1 : 0;
}
