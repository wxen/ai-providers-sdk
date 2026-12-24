/* Inspect a synthetic request without a key or a network connection. */
#include "ai_providers.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    const char *input = "{\"op\":\"request\",\"provider\":\"openai-responses\","
                        "\"model\":\"gpt-6.3-astra\",\"effort\":\"medium\","
                        "\"messages\":[{\"role\":\"user\",\"content\":\"Hello\"}]}";
    char *result = aip_call(input);
    if (!result) return 1;
    /* Never print an authenticated request. Parse its JSON in your application. */
    puts(result);
    int ok = strstr(result, "\"ok\":true") != NULL;
    aip_free(result);
    return ok ? 0 : 1;
}
