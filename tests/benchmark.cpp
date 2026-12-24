#include "ai_providers.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

static void submit(aip_stream *s, const std::string &payload, bool end = false) {
    auto *r = aip_stream_push(s, payload.data(), payload.size(), end);
    if (!r || !std::strstr(r, "\"ok\":true")) std::abort();
    aip_free(r);
}
int main() {
    using Clock = std::chrono::steady_clock;
    std::string token = "data: {\"choices\":[{\"delta\":{\"content\":\"token\"}}]}\n\n";
    std::string args =
        "data: {\"type\":\"response.function_call_arguments.delta\",\"output_index\":0,\"delta\":\"" +
        std::string(64, 'a') + "\"}\n\n";
    for (bool early : {false, true}) {
        for (int group : {1, 16}) {
            std::string batch;
            for (int i = 0; i < group; ++i)
                batch += token;
            auto *s = aip_stream_new(early ? "{\"provider\":\"openai\",\"incrementalTools\":true}"
                                           : "{\"provider\":\"openai\"}");
            if (!s) return 1;
            auto start = Clock::now();
            constexpr int count = 100000;
            for (int i = 0; i < count; i += group)
                submit(s, batch);
            submit(s, "data: [DONE]\n\n", true);
            auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
            std::cout << "early=" << early << " batch=" << group << " events/s=" << int(count / elapsed)
                      << "\n";
            aip_stream_free(s);
        }
        for (int bytes : {16384, 65536, 262144, 524288}) {
            auto *s =
                aip_stream_new(early ? "{\"provider\":\"openai-responses\",\"incrementalTools\":true}"
                                     : "{\"provider\":\"openai-responses\"}");
            if (!s) return 1;
            submit(s, "data: "
                      "{\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":"
                      "\"function_call\",\"call_id\":\"1\",\"name\":\"sample\"}}\n\n");
            submit(s, R"(data: {"type":"response.function_call_arguments.delta","delta":"{\"q\":\""}

)");
            auto start = Clock::now();
            for (int i = 0; i < bytes; i += 64)
                submit(s, args);
            submit(s, R"(data: {"type":"response.function_call_arguments.delta","delta":"\"}"}

data: {"type":"response.completed","response":{"status":"completed"}}

)",
                   true);
            auto us =
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
            std::cout << "early=" << early << " args=" << bytes << " us=" << us << "\n";
            aip_stream_free(s);
        }
    }
}
