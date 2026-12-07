# pico-json-reader

A JSON reader library for the Raspberry Pi Pico using C and the jsmn JSON parser. 

This library provides methods to read values from JSON strings by leveraging the 
jsmn JSON parser which tokenizes the JSON string.


## Scope

pico-json-reader is a **reader / tokenizer-layer** library on top of
[jsmn](https://github.com/zserge/jsmn). Two consequences for consumers:

- **No unescaping:** jsmn returns raw spans into the source text, so
  string values arrive still escaped (`\"`, `\\`, `\uXXXX`, ...).
  Consumers do their own unescaping.
- **Reader-only:** there is no generation/serialization side, by
  design. Consumers that need to write JSON bring their own.


## Usage

See the example directory for an example of how to use the pico-json-reader submodule.


### git submodule

Use git to add pico-json-reader as a submodule to your project.

> git submodule add https://github.com/bnielsen1965/pico-json-reader.git

> git submodule update --init --recursive


### CMakeLists.txt

Add the following to your project's CMakeLists.txt file:

    add_subdirectory(pico-json-reader build_pico-json-reader)


    target_link_libraries(my_project 
        pico_stdlib 
        pico-json-reader
    )



### JSON, parser and tokens

Your project will need a JSON string to be parsed, a jsmn_parser structure, 
and jsmntok_t token array to store the tokens. Your program must include the 
`pico-json-reader.h` header, declare the jsmn objects and provide a JSON string.


```c

#include "pico/stdlib.h"
#include "pico-json-reader.h"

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
  "  \"end\": [3,2,1]\n" \
  "}"

int main() {
  jsmn_parser parser;
	jsmntok_t *tokens;

  ...

}
```


Use the json_parse_tokens method to parse the JSON string and store the tokens in the token array.


```c

   ...

  json_parse_tokens(&parser, (char*)TEST_JSON, &tokens);

  ...

```


After the JSON is parsed and tokenized the json methods can be used to extract values based on keys.


```c

  ...

  int err;
  char *test_s = NULL;
  char *sub_title_s = NULL;
  int first_i = 0;
  if ((err = json_get_value_s("test", &test_s, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  if ((err = json_get_value_s("sub.title", &sub_title_s, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  if ((err = json_get_value_i("first", &first_i, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  printf("Restuls: test = %s, sub.title = %s, first = %d\n", test_s, sub_title_s, first_i);

  ...

```

Complete example:
```c


#include "pico/stdlib.h"
#include "pico-json-reader.h"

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
  "  \"end\": [3,2,1]\n" \
  "}"

int main() {
  jsmn_parser parser;
	jsmntok_t *tokens;

  json_parse_tokens(&parser, (char*)TEST_JSON, &tokens);

  int err;
  char *test_s = NULL;
  char *sub_title_s = NULL;
  int first_i = 0;
  if ((err = json_get_value_s("test", &test_s, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  if ((err = json_get_value_s("sub.title", &sub_title_s, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  if ((err = json_get_value_i("first", &first_i, (char*)TEST_JSON, tokens, 0)) != JSON_ERR_NONE) {
    printf("Error: %s\n", json_error_string(err));
    return 1;
  }

  printf("Results: test = %s, sub.title = %s, first = %d\n", test_s, sub_title_s, first_i);

  return 0;
}

```


## Input size limits

`MAX_JSON_INPUT_LENGTH` defaults to **4096** bytes. `json_length()`
caps the input at that define, and `json_parse_tokens()` rejects
longer input with `JSON_ERR_INVALID`.

Consumers parsing larger documents must override the define before
including the header (or via a compiler flag, e.g.
`-DMAX_JSON_INPUT_LENGTH=24576`):

```c
#define MAX_JSON_INPUT_LENGTH (24 * 1024)
#include "pico-json-reader.h"
```

> Historical note: the token *count* pass (`json_token_count()`) has
> always respected the cap, while the parse pass used the full
> `strlen()`. Oversized input therefore used to fail in confusing ways
> (truncated token count vs. full parse); it now fails loudly with
> `JSON_ERR_INVALID` up front.


## User Methods

The following are the user methods that are commonly used. There are additional methods 
that may be of use in certain scenarios.



### int json_parse_tokens (jsmn_parser *parser, char *json, jsmntok_t **tokens)

Parse the provided JSON string and allocate tokens into the provided tokens pointer.
NOTE: The caller is responsible for freeing the allocated memory for the tokens array.

Returns the number of tokens allocated into the tokens pointer, or JSONErrorCode on failure.



### int json_get_value_s (char *key, char **value, const char *json, jsmntok_t *tokens, int start_token)

Get the string value for the given key from the provided JSON string.
NOTE: The caller is responsible for freeing the allocated memory.

Returns JSON_ERR_NONE on success or JSONErrorCode on failure.



### int json_get_value_i (char *key, int *value, const char *json, jsmntok_t *tokens, int start_token)

Retrieve an integer value from a JSON object at the given key.
Return JSON_ERR_NONE on success, JSONErrorCode on failure.



### int json_get_value_d (char *key, double *value, const char *json, jsmntok_t *tokens, int start_token)

Retrieve an double value from a JSON object at the given key.

Return JSON_ERR_NONE on success, JSONErrorCode on failure.



### int json_get_value_b (char *key, bool *value, const char *json, jsmntok_t *tokens, int start_token)

Retrieve an boolean value from a JSON object at the given key.

Return JSON_ERR_NONE on success, JSONErrorCode on failure.




### const char * json_error_string (JSONErrorCode result)

Converts a JSONErrorCode to a human-readable string.

Returns a pointer to a static string representing the error code.


## Running the tests

The `test/` directory builds the library and its regression tests on
the host — no Pico SDK required:

```shell
cmake -S test -B build/test && cmake --build build/test
./build/test/pico-json-reader-tests        # or: ctest --test-dir build/test
```

With sanitizers (requires a working ASan/UBSan runtime; the
malloc-counting shim is disabled automatically in that build):

```shell
cmake -S test -B build/test-asan -DJSON_TESTS_ASAN=ON
cmake --build build/test-asan && ./build/test-asan/pico-json-reader-tests
```

The on-device example in `example/` is built separately with the Pico
SDK — see `example/README.md`.
