"""Regenerate localized protocol diagrams using only Python's standard library."""
from html import escape
from pathlib import Path

DEST = Path(__file__).resolve().parents[1] / "docs" / "media"
DEST.mkdir(parents=True, exist_ok=True)
WORDS = {
    "en": (
        "One interface for model and media services",
        "The app owns the connection. The SDK translates requests and events.",
        ("Application", "Prompts and tools", "Text and completed calls"),
        ("Provider SDK", "Build the request", "Validate streamed events"),
        ("Transport", "HTTPS or WebSocket", "Provider response"),
    ),
    "zh-CN": (
        "统一接入模型与多媒体服务",
        "应用管理网络连接，SDK 负责请求转换与事件解析。",
        ("应用", "提示词与工具", "文本与完整的工具调用"),
        ("服务适配 SDK", "构建请求", "验证流式事件"),
        ("传输层", "HTTPS 或 WebSocket", "接收服务响应"),
    ),
    "ja": (
        "モデルとメディアを共通の API で扱う",
        "接続はアプリが管理し、SDK がリクエストとイベントを変換します。",
        ("アプリ", "指示とツール", "テキストと確定した呼び出し"),
        ("プロバイダー SDK", "リクエストを構築", "ストリームを検証"),
        ("通信層", "HTTPS または WebSocket", "サービスの応答"),
    ),
}


def label(x, y, text, size, color="#edf6fa", weight=500, anchor="start"):
    return (
        f'<text x="{x}" y="{y}" text-anchor="{anchor}" font-size="{size}" '
        f'font-weight="{weight}" fill="{color}">{escape(text)}</text>'
    )


def diagram(lang, words):
    title, description, *nodes = words
    body = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="1240" height="448" '
        'viewBox="0 0 1240 448" role="img" aria-labelledby="title desc">',
        f'<title id="title">{escape(title)}</title>',
        f'<desc id="desc">{escape(description)}</desc>',
        '<defs><linearGradient id="bg" x1="0" y1="0" x2="1" y2="1">'
        '<stop stop-color="#121c30"/><stop offset="1" stop-color="#0c1520"/>'
        '</linearGradient></defs>',
        '<rect width="1240" height="448" rx="26" fill="url(#bg)"/>',
        '<g font-family="Inter, Avenir Next, Helvetica Neue, PingFang SC, Hiragino Sans, sans-serif">',
        label(54, 73, title, 40, weight=650),
        label(56, 116, description, 23, "#acbed4", 400),
        '<g fill="none" stroke-linecap="round" stroke-width="3">',
    ]
    for x in (375, 782):
        body += [
            f'<path d="M{x} 260h83m-12-9 12 9-12 9" stroke="#82e6c6"/>',
            f'<path d="M{x+83} 338h-83m12-9-12 9 12 9" stroke="#9ab9ff"/>',
        ]
    body.append("</g>")
    for index, (name, send, receive) in enumerate(nodes):
        x = 53 + index * 407
        accent = "#81e4c6" if index == 1 else "#3c4b61"
        fill = "#123034" if index == 1 else "#192537"
        body += [
            f'<rect x="{x}" y="163" width="320" height="230" rx="20" '
            f'fill="{fill}" stroke="{accent}" stroke-width="1.5"/>',
            label(x + 25, 211, name, 26, weight=600),
            f'<path d="M{x+25} 231h270" stroke="#41566e"/>',
            f'<circle cx="{x+31}" cy="268" r="5" fill="#82e6c6"/>',
            label(x + 49, 275, send, 19, "#ceeee7", 450),
            f'<circle cx="{x+31}" cy="332" r="5" fill="#9ab9ff"/>',
            label(x + 49, 339, receive, 19, "#c6d7f8", 450),
        ]
    return "\n".join([*body, "</g>", "</svg>", ""])


for language, strings in WORDS.items():
    (DEST / f"flow.{language}.svg").write_text(diagram(language, strings), encoding="utf-8")
