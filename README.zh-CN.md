# AI Providers SDK

[English](README.en.md) · [简体中文](README.zh-CN.md) · [日本語](README.ja.md)

为本地 AI 应用提供统一的 C 接口，底层用 C++17 实现。应用以同一种会话格式组织消息，SDK 按服务商协议构建请求。应用通过自己的网络层发送请求后，SDK 提取文本、工具调用和用量。运行库本身无需账号或后台服务。

[Responses 缓存计量](docs/responses-cache.md)区分命中、不同保留时长的写入和普通输入。针对支持的 OpenAI 官方模型，客户端可选择把稳定指令放在开头的开发者消息中。

[Messages 用量统计](docs/providers.md#conflicting-usage-counters)会分别保留普通输入、缓存读取和写入。服务同时返回兼容字段时优先采用原生计数，后续原生计数修正为零也会生效。

[DeepSeek 适配](docs/integration.md#deepseek-accounting-and-closure)区分未上报的缓存数据和明确的零命中。最后一次请求可用已有工具结果作答，不再提供新的工具调用。

即使 OpenAI Responses 流以 HTTP 200 开始，SDK 也能[识别余额不足](docs/providers.md)。宿主应用根据是否已经输出或执行操作，决定能否切换到已配置的备用密钥。

[流式解码](docs/integration.md#length-delimited-input)会检查 JSON 事件和工具参数是否完整，再把调用交给应用。

![应用通过 SDK 生成请求，由传输层发送。SDK 验证响应后将结果交回应用。](docs/media/flow.zh-CN.svg)

## 功能

* 支持 OpenAI Responses 和 Chat Completions、Anthropic Messages、DeepSeek 与 Gemini。兼容网关可分别配置接口根地址和独立凭证。
* 支持 MCP 和 OpenAI 工具定义、SSE 增量解析、按模型映射思考深度。连续工具调用需要的服务商状态只保留在隔离的内存中。
* 可查看[实际发送的思考参数与输出上限](docs/effort.md)，并在发送前发现已知的不兼容配置。
* 提供 GPT Image、Gemini Omni 与 Veo、Gemini Live、GPT-Live、ElevenLabs、Deepgram 的请求和响应适配。应用负责媒体采集、播放和网络传输。
* 可通过 Exa、Tavily、Brave 或 DeepSeek [搜索网页](docs/web.md)，也可通过 Exa、Tavily 或 DeepSeek 读取单个已获准访问的 HTTPS 页面。Tavily 免密模式需要明确开启。
* 显式判断重试及路由切换条件。流式响应中提前交付完整工具调用的选项默认关闭。

## 构建与测试

需要 CMake 3.19 或更高版本及支持 C++17 的编译器。以下命令在配置时下载固定版本的 nlohmann/json 头文件。离线构建可预装 nlohmann/json 3.11 及以上版本，或将下载选项替换为 `-DAIP_JSON_INCLUDE_DIR=/path/to/include`。

```sh
cmake -S . -B build -DAIP_FETCH_JSON=ON -DAIP_BUILD_TESTS=ON -DAIP_BUILD_EXAMPLE=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

[C 示例](examples/inspect.c)仅构建请求。可以链接 `ai_providers::ai_providers`，也可以按照[集成指南](docs/integration.md)直接编译源码。库本身不会联网，应用向服务商发出请求后可能产生费用。

## 集成与维护

* [C 接口、工具历史和流式解析](docs/integration.md)
* [媒体、语音、搜索和路由示例](docs/providers.md)
* [验证范围和可复现的基准测试](docs/validation.md)
* [服务商资料与维护流程](docs/maintenance.md)
* [更新日志](CHANGELOG.md)

完整请求和服务商的私有状态包含敏感数据。请将密钥保存在受保护的存储中，绑定可信来源，并从日志、诊断和同步内容中排除。

采用 [MIT 协议](LICENSE)。请同时查看[第三方声明](THIRD_PARTY.md)。
