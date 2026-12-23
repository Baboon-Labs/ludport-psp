/* Host test for ludport_json (run with: make test). */
#include <stdio.h>
#include <string.h>

#include "ludport_json.h"

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

int main(void) {
    const char *welcome =
        "{\"t\":\"welcome\",\"v\":1,\"you\":\"p_a\",\"room\":\"ABCDE\",\"players\":{"
        "\"p_a\":{\"name\":\"PSP\",\"state\":{}},"
        "\"p_b\":{\"name\":\"Ana \\\"A\\\" \\u00e9\",\"state\":{\"x\":12.5,\"y\":-3,\"tags\":[1,{\"x\":9}]}}},"
        "\"shared\":{},\"limits\":{\"maxFrameBytes\":2048}}";
    const char *players, *cursor = NULL, *value;
    char key[40], text[40];
    double n;
    int count = 0;

    CHECK(ludport_json_as_string(ludport_json_get(welcome, "room"), text, sizeof(text)) == 0);
    CHECK(strcmp(text, "ABCDE") == 0);
    CHECK(ludport_json_get(welcome, "x") == NULL); /* nested keys are not direct members */
    players = ludport_json_get(welcome, "players");
    CHECK(players != NULL);
    while (ludport_json_next(players, &cursor, key, sizeof(key), &value)) {
        count++;
        if (strcmp(key, "p_b") == 0) {
            const char *state = ludport_json_get(value, "state");
            CHECK(ludport_json_as_string(ludport_json_get(value, "name"), text, sizeof(text)) == 0);
            CHECK(strcmp(text, "Ana \"A\" ?") == 0);
            CHECK(ludport_json_as_number(ludport_json_get(state, "x"), &n) == 0 && n == 12.5);
            CHECK(ludport_json_as_number(ludport_json_get(state, "y"), &n) == 0 && n == -3);
            CHECK(ludport_json_as_number(ludport_json_get(state, "tags"), &n) != 0);
        }
    }
    CHECK(count == 2);
    CHECK(ludport_json_as_number(NULL, &n) != 0);
    CHECK(ludport_json_get("{\"a\":", "a") == NULL);
    CHECK(ludport_json_skip("{\"a\":[1,2}") == NULL);
    CHECK(ludport_json_as_string("\"cut", text, sizeof(text)) != 0);
    CHECK(ludport_json_as_string("\"truncated text\"", text, 5) == 0 && strcmp(text, "trun") == 0);

    if (failures) return 1;
    printf("ludport_json: all checks passed\n");
    return 0;
}
