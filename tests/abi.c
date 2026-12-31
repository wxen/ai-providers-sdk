#include "ai_providers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int matches(char *value, const char *expected) {
    int success = value != NULL && strstr(value, expected) != NULL;
    aip_free(value);
    return success;
}

#define CHECK(test)                                                                                    \
    do {                                                                                               \
        if (!(test)) {                                                                                 \
            fprintf(stderr, "ABI check at line %d failed\n", __LINE__);                                \
            return 1;                                                                                  \
        }                                                                                              \
    } while (0)

int main(void) {
    CHECK(AIP_API_VERSION == 1);
    aip_free(NULL);
    aip_context_free(NULL);
    aip_stream_free(NULL);
    CHECK(matches(aip_call(NULL), "\"ok\":false"));
    CHECK(matches(aip_call("{"), "invalid_json"));
    CHECK(matches(aip_context_call(NULL, "{}"), "\"ok\":false"));
    CHECK(matches(aip_stream_push(NULL, NULL, 0, 1), "\"ok\":false"));
    CHECK(aip_stream_new("{\"provider\":\"missing\"}") == NULL);
    CHECK(aip_context_stream_new(NULL, "{}") == NULL);
    CHECK(matches(aip_call("{\"op\":\"request\",\"provider\":\"tavily\","
                            "\"webAction\":\"search\",\"query\":\"docs\",\"keyless\":true}"),
                  "\"X-Tavily-Access-Mode\":\"keyless\""));
    CHECK(matches(aip_call("{\"op\":\"parse\",\"provider\":\"brave\",\"webAction\":\"search\","
                            "\"data\":{\"web\":{\"results\":[{\"url\":\"https://example.org\","
                            "\"description\":\"snippet\"}]}}}"),
                  "\"text\":\"snippet\""));
    CHECK(matches(aip_call("{\"op\":\"request\",\"provider\":\"brave\","
                            "\"webAction\":\"read\",\"url\":\"https://example.org\"}"),
                  "\"unsupported_operation\""));
    CHECK(matches(aip_call("{\"op\":\"request\",\"provider\":\"deepseek\",\"apiKey\":\"fixture\","
                            "\"webAction\":\"search\",\"query\":\"docs\"}"),
                  "\"url\":\"https://api.deepseek.com/v1/tools/search\""));
    CHECK(matches(aip_call("{\"op\":\"parse\",\"provider\":\"deepseek\",\"webAction\":\"read\","
                            "\"url\":\"https://example.org\",\"data\":{\"title\":\"\","
                            "\"content\":\"page\"}}"),
                  "\"url\":\"https://example.org\""));
    aip_context *ctx = aip_context_new();
    CHECK(ctx != NULL);
    CHECK(aip_context_stream_new(ctx, "{\"provider\":\"deepseek\"}") == NULL);
    char *r = aip_context_call(ctx, "{\"op\":\"request\",\"provider\":\"deepseek\","
                                    "\"model\":\"deepseek-flash\",\"stream\":true,"
                                    "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}");
    CHECK(matches(r, "\"ok\":true"));
    aip_stream *s = aip_context_stream_new(ctx, "{\"provider\":\"deepseek\"}");
    CHECK(s);
    CHECK(aip_context_stream_new(ctx, "{\"provider\":\"deepseek\"}") == NULL);
    /* Freeing the context first must not leave the stream with dangling state. */
    aip_context_free(ctx);
    const char *event = "data: {\"choices\":[{\"delta\":{\"content\":\"hi\"},"
                        "\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
    CHECK(matches(aip_stream_push(s, event, strlen(event), 1), "\"text\":\"hi\""));
    CHECK(matches(aip_stream_push(s, NULL, 0, 1), "stream_closed"));
    aip_stream_free(s);
    /* The stream ABI accepts an explicit length, including any embedded zero. */
    const char invalid[] = "data: {\"choices\":[{\"delta\":{\"content\":\"hi\"},"
                           "\"finish_reason\":\"stop\"}]}\0{}\n\n";
    s = aip_stream_new("{\"provider\":\"deepseek\"}");
    CHECK(s);
    CHECK(matches(aip_stream_push(s, invalid, sizeof(invalid) - 1, 1), "invalid_json"));
    CHECK(matches(aip_stream_push(s, NULL, 0, 1), "stream_closed"));
    aip_stream_free(s);
    puts("C ABI checks passed.");
    return 0;
}
