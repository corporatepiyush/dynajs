// covers: contract dyna:llm.* -- spec for Anthropic, OpenAI, APIError, MessageAccumulator, MCPServer, and MCPClient
import { describeModule, verify } from "dyna:test";
import {
    Anthropic,
    APIError,
    BatchResults,
    ChatCompletionAccumulator,
    ChatCompletionStream,
    MCPClient,
    MCPServer,
    MessageAccumulator,
    MessageStream,
    OpenAI,
} from "dyna:llm";
import { App } from "dyna:http";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const m = describeModule("dyna:llm");

function encodeSse(events) {
    return events
        .map(([ev, data]) => {
            const payload = typeof data === "string" ? data : JSON.stringify(data);
            return ev ? `event: ${ev}\ndata: ${payload}\n\n` : `data: ${payload}\n\n`;
        })
        .join("");
}

function makeAnthropicStreamEvents(model, text) {
    return [
        [
            "message_start",
            {
                type: "message_start",
                message: {
                    id: "msg_stream_1",
                    type: "message",
                    role: "assistant",
                    model,
                    content: [],
                    stop_reason: null,
                    stop_sequence: null,
                    usage: { input_tokens: 10, output_tokens: 1 },
                },
            },
        ],
        [
            "content_block_start",
            { type: "content_block_start", index: 0, content_block: { type: "thinking", thinking: "", signature: "" } },
        ],
        [
            "content_block_delta",
            { type: "content_block_delta", index: 0, delta: { type: "thinking_delta", thinking: "plan" } },
        ],
        [
            "content_block_delta",
            { type: "content_block_delta", index: 0, delta: { type: "signature_delta", signature: "sig_abc" } },
        ],
        ["content_block_stop", { type: "content_block_stop", index: 0 }],
        [
            "content_block_start",
            { type: "content_block_start", index: 1, content_block: { type: "text", text: "" } },
        ],
        [
            "content_block_delta",
            { type: "content_block_delta", index: 1, delta: { type: "text_delta", text: text.slice(0, 4) } },
        ],
        ["ping", { type: "ping" }],
        [
            "content_block_delta",
            { type: "content_block_delta", index: 1, delta: { type: "text_delta", text: text.slice(4) } },
        ],
        ["content_block_stop", { type: "content_block_stop", index: 1 }],
        [
            "message_delta",
            {
                type: "message_delta",
                delta: { stop_reason: "end_turn", stop_sequence: null },
                usage: { output_tokens: 12 },
            },
        ],
        ["message_stop", { type: "message_stop" }],
    ];
}

function makeOpenAIStreamSse(model) {
    return encodeSse([
        [
            null,
            {
                id: "chatcmpl-s1",
                object: "chat.completion.chunk",
                created: 1700000000,
                model,
                choices: [{ index: 0, delta: { role: "assistant", content: "Hel" }, finish_reason: null }],
            },
        ],
        [
            null,
            {
                id: "chatcmpl-s1",
                object: "chat.completion.chunk",
                created: 1700000000,
                model,
                choices: [{ index: 0, delta: { content: "lo!" }, finish_reason: "stop" }],
            },
        ],
        [
            null,
            {
                id: "chatcmpl-s1",
                object: "chat.completion.chunk",
                created: 1700000000,
                model,
                choices: [],
                usage: { prompt_tokens: 5, completion_tokens: 2, total_tokens: 7 },
            },
        ],
        [null, "[DONE]"],
    ]);
}

function float32ToBase64(values) {
    const f32 = new Float32Array(values);
    const bytes = new Uint8Array(f32.buffer);
    let bin = "";
    for (let i = 0; i < bytes.length; i++) {
        bin += String.fromCharCode(bytes[i]);
    }
    return btoa(bin);
}

function createMockServer() {
    const requests = [];
    let retryCounter = 0;
    const app = new App({ port: 0, host: "127.0.0.1" });

    app.post("/v1/messages", (req) => {
        const body = JSON.parse(req.body);
        requests.push({ method: "POST", path: req.path, headers: req.headers, body });
        if (body.model === "retry-once") {
            retryCounter++;
            if (retryCounter === 1) {
                return {
                    status: 429,
                    contentType: "application/json",
                    headers: { "retry-after-ms": "10", "request-id": "req_retry_1" },
                    body: JSON.stringify({
                        type: "error",
                        error: { type: "rate_limit_error", message: "slow down" },
                        request_id: "req_retry_1",
                    }),
                };
            }
        }
        if (body.model === "err-400") {
            return {
                status: 400,
                contentType: "application/json",
                headers: { "request-id": "req_400" },
                body: JSON.stringify({
                    type: "error",
                    error: { type: "invalid_request_error", message: "bad param" },
                    request_id: "req_body_400",
                }),
            };
        }
        if (body.model === "stream-err") {
            return {
                status: 200,
                contentType: "text/event-stream",
                headers: { "request-id": "req_serr" },
                body: encodeSse([
                    makeAnthropicStreamEvents(body.model, "hi")[0],
                    ["error", { type: "error", error: { type: "overloaded_error", message: "busy" } }],
                ]),
            };
        }
        if (body.model === "stream-eof") {
            return {
                status: 200,
                contentType: "text/event-stream",
                headers: { "request-id": "req_seof" },
                body: encodeSse([makeAnthropicStreamEvents(body.model, "hi")[0]]),
            };
        }
        if (body.stream) {
            return {
                status: 200,
                contentType: "text/event-stream",
                headers: { "request-id": "req_stream_1" },
                body: encodeSse(makeAnthropicStreamEvents(body.model, "Hello Claude")),
            };
        }
        return {
            status: 200,
            contentType: "application/json",
            headers: { "request-id": "req_msg_1" },
            body: JSON.stringify({
                id: "msg_1",
                type: "message",
                role: "assistant",
                model: body.model,
                content: [{ type: "text", text: "ok-anthropic" }],
                stop_reason: "end_turn",
                stop_sequence: null,
                usage: { input_tokens: 4, output_tokens: 2 },
            }),
        };
    });

    app.post("/v1/messages/count_tokens", (req) => {
        const body = JSON.parse(req.body);
        requests.push({ method: "POST", path: req.path, headers: req.headers, body });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({ input_tokens: 77 }),
        };
    });

    app.post("/v1/messages/batches", (req) => {
        const body = JSON.parse(req.body);
        requests.push({ method: "POST", path: req.path, headers: req.headers, body });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                id: "msgbatch_1",
                type: "message_batch",
                processing_status: "in_progress",
                request_counts: { processing: body.requests.length, succeeded: 0, errored: 0, canceled: 0, expired: 0 },
                ended_at: null,
                created_at: "2026-12-16T00:00:00Z",
                expires_at: "2026-12-17T00:00:00Z",
                cancel_initiated_at: null,
                results_url: null,
            }),
        };
    });

    app.get("/v1/messages/batches", (req) => {
        requests.push({ method: "GET", path: req.path, query: req.query, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                data: [
                    {
                        id: "msgbatch_1",
                        type: "message_batch",
                        processing_status: "ended",
                        request_counts: { processing: 0, succeeded: 1, errored: 0, canceled: 0, expired: 0 },
                        ended_at: "2026-12-16T01:00:00Z",
                        created_at: "2026-12-16T00:00:00Z",
                        expires_at: "2026-12-17T00:00:00Z",
                        cancel_initiated_at: null,
                        results_url: "/v1/messages/batches/msgbatch_1/results",
                    },
                ],
                has_more: false,
                first_id: "msgbatch_1",
                last_id: "msgbatch_1",
            }),
        };
    });

    app.get("/v1/messages/batches/:id/results", (req) => {
        requests.push({ method: "GET", path: req.path, params: req.params, headers: req.headers });
        const line1 = JSON.stringify({
            custom_id: "req-1",
            result: {
                type: "succeeded",
                message: {
                    id: "msg_b1",
                    type: "message",
                    role: "assistant",
                    model: "claude-test",
                    content: [{ type: "text", text: "batch-ok" }],
                    stop_reason: "end_turn",
                    stop_sequence: null,
                    usage: { input_tokens: 2, output_tokens: 2 },
                },
            },
        });
        const line2 = JSON.stringify({
            custom_id: "req-2",
            result: { type: "canceled" },
        });
        return {
            status: 200,
            contentType: "application/x-jsonl",
            headers: { "request-id": "req_batch_res" },
            body: line1 + "\r\n\r\n" + line2,
        };
    });

    app.post("/v1/messages/batches/:id/cancel", (req) => {
        requests.push({ method: "POST", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                id: req.params.id,
                type: "message_batch",
                processing_status: "canceling",
                request_counts: { processing: 1, succeeded: 0, errored: 0, canceled: 0, expired: 0 },
                ended_at: null,
                created_at: "2026-12-16T00:00:00Z",
                expires_at: "2026-12-17T00:00:00Z",
                cancel_initiated_at: "2026-12-16T00:05:00Z",
                results_url: null,
            }),
        };
    });

    app.get("/v1/messages/batches/:id", (req) => {
        requests.push({ method: "GET", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                id: req.params.id,
                type: "message_batch",
                processing_status: "ended",
                request_counts: { processing: 0, succeeded: 1, errored: 0, canceled: 0, expired: 0 },
                ended_at: "2026-12-16T01:00:00Z",
                created_at: "2026-12-16T00:00:00Z",
                expires_at: "2026-12-17T00:00:00Z",
                cancel_initiated_at: null,
                results_url: null,
            }),
        };
    });

    app.del("/v1/messages/batches/:id", (req) => {
        requests.push({ method: "DELETE", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({ id: req.params.id, type: "message_batch_deleted" }),
        };
    });

    app.post("/v1/files", (req) => {
        requests.push({ method: "POST", path: req.path, headers: req.headers, body: req.body });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                id: "file_1",
                type: "file",
                filename: "note.txt",
                mime_type: "text/plain",
                size_bytes: 5,
                created_at: "2026-12-16T00:00:00Z",
                downloadable: true,
                expires_at: null,
            }),
        };
    });

    app.get("/v1/files", (req) => {
        requests.push({ method: "GET", path: req.path, query: req.query, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                data: [
                    {
                        id: "file_1",
                        type: "file",
                        filename: "note.txt",
                        mime_type: "text/plain",
                        size_bytes: 5,
                        created_at: "2026-12-16T00:00:00Z",
                        downloadable: true,
                    },
                ],
                next_page: null,
            }),
        };
    });

    app.get("/v1/files/:id/content", (req) => {
        requests.push({ method: "GET", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/octet-stream",
            body: "hello",
        };
    });

    app.get("/v1/files/:id", (req) => {
        requests.push({ method: "GET", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                id: req.params.id,
                type: "file",
                filename: "note.txt",
                mime_type: "text/plain",
                size_bytes: 5,
                created_at: "2026-12-16T00:00:00Z",
                downloadable: true,
            }),
        };
    });

    app.del("/v1/files/:id", (req) => {
        requests.push({ method: "DELETE", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({ id: req.params.id, type: "file_deleted" }),
        };
    });

    app.get("/v1/models", (req) => {
        requests.push({ method: "GET", path: req.path, query: req.query, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                object: "list",
                data: [{ id: "model-alpha", type: "model" }],
                has_more: false,
                first_id: "model-alpha",
                last_id: "model-alpha",
            }),
        };
    });

    app.get("/v1/models/:id", (req) => {
        requests.push({ method: "GET", path: req.path, params: req.params, headers: req.headers });
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({ id: req.params.id, type: "model" }),
        };
    });

    app.post("/v1/chat/completions", (req) => {
        const body = JSON.parse(req.body);
        requests.push({ method: "POST", path: req.path, headers: req.headers, body });
        if (body.stream) {
            return {
                status: 200,
                contentType: "text/event-stream",
                headers: { "x-request-id": "oai_stream_1" },
                body: makeOpenAIStreamSse(body.model),
            };
        }
        return {
            status: 200,
            contentType: "application/json",
            headers: { "x-request-id": "oai_chat_1" },
            body: JSON.stringify({
                id: "chatcmpl-1",
                object: "chat.completion",
                created: 1700000000,
                model: body.model,
                choices: [
                    {
                        index: 0,
                        message: { role: "assistant", content: "ok-openai", refusal: null },
                        finish_reason: "stop",
                        logprobs: null,
                    },
                ],
                usage: { prompt_tokens: 3, completion_tokens: 2, total_tokens: 5 },
            }),
        };
    });

    app.post("/v1/embeddings", (req) => {
        const body = JSON.parse(req.body);
        requests.push({ method: "POST", path: req.path, headers: req.headers, body });
        if (body.model === "bad-emb") {
            return {
                status: 200,
                contentType: "application/json",
                body: JSON.stringify({
                    object: "list",
                    model: body.model,
                    data: [{ object: "embedding", index: 0, embedding: "not-valid-base64!!!" }],
                    usage: { prompt_tokens: 1, total_tokens: 1 },
                }),
            };
        }
        const emb =
            body.encoding_format === "float"
                ? [1.5, -2.25, 0.5]
                : float32ToBase64([1.5, -2.25, 0.5]);
        return {
            status: 200,
            contentType: "application/json",
            body: JSON.stringify({
                object: "list",
                model: body.model,
                data: [{ object: "embedding", index: 0, embedding: emb }],
                usage: { prompt_tokens: 2, total_tokens: 2 },
            }),
        };
    });

    app.start();
    return {
        app,
        base: "http://127.0.0.1:" + app.port,
        requests,
        resetRetries() {
            retryCounter = 0;
        },
    };
}

// ============================================================================
// APIError
// ============================================================================
m.cls("APIError", (c) => {
    c.fn("constructor", (t) => {
        t.it("populates status, type, requestId, retryAfterMs, retryable, headers, and body", (a) => {
            const e429 = new APIError("rate limited", {
                status: 429,
                type: "rate_limit_error",
                requestId: "req_1",
                retryAfterMs: 2500,
                headers: { "retry-after": "2.5" },
                body: { error: { type: "rate_limit_error" } },
            });
            a.expect(e429).toBeInstanceOf(Error);
            a.expect(e429).toBeInstanceOf(APIError);
            a.expect(e429.message).toBe("rate limited");
            a.expect(e429.status).toBe(429);
            a.expect(e429.type).toBe("rate_limit_error");
            a.expect(e429.requestId).toBe("req_1");
            a.expect(e429.retryAfterMs).toBe(2500);
            a.expect(e429.retryable).toBe(true);
            a.expect(e429.headers["retry-after"]).toBe("2.5");
            a.expect(e429.body.error.type).toBe("rate_limit_error");

            const e400 = new APIError("bad", { status: 400, type: "invalid_request_error" });
            a.expect(e400.retryable).toBe(false);
            a.expect(e400.requestId).toBeNull();
            a.expect(e400.retryAfterMs).toBeNull();
            a.expect(e400.headers).toBeNull();

            const eConn = new APIError("net down", { status: 0, type: "connection_error" });
            a.expect(eConn.retryable).toBe(true);

            const eAborted = new APIError("aborted", { status: 0, type: "aborted" });
            a.expect(eAborted.retryable).toBe(false);

            const eDef = new APIError();
            a.expect(eDef.status).toBe(0);

            verify.hostileArgs(a, (arg) => new APIError("x", arg));
            verify.prototypeIntegrity(a, () => {
                new APIError("ok", { status: 500, type: "api_error" });
            });
        });
    });
});

// ============================================================================
// MessageAccumulator
// ============================================================================
m.cls("MessageAccumulator", (c) => {
    c.fn("feed", (t) => {
        t.it("accumulates split SSE chunks including thinking, text, and tool_use JSON", (a) => {
            const acc = new MessageAccumulator();
            a.expect(acc.message).toBeNull();
            a.expect(acc.done).toBe(false);

            const raw = encodeSse([
                ...makeAnthropicStreamEvents("claude-test", "Hello World").slice(0, -2),
                [
                    "content_block_start",
                    {
                        type: "content_block_start",
                        index: 2,
                        content_block: { type: "tool_use", id: "tu_1", name: "calc", input: {} },
                    },
                ],
                [
                    "content_block_delta",
                    { type: "content_block_delta", index: 2, delta: { type: "input_json_delta", partial_json: '{"x":' } },
                ],
                [
                    "content_block_delta",
                    { type: "content_block_delta", index: 2, delta: { type: "input_json_delta", partial_json: "42}" } },
                ],
                ["content_block_stop", { type: "content_block_stop", index: 2 }],
                [
                    "content_block_start",
                    {
                        type: "content_block_start",
                        index: 3,
                        content_block: { type: "tool_use", id: "tu_bad", name: "broken", input: {} },
                    },
                ],
                [
                    "content_block_delta",
                    { type: "content_block_delta", index: 3, delta: { type: "input_json_delta", partial_json: "{bad" } },
                ],
                ["content_block_stop", { type: "content_block_stop", index: 3 }],
                [
                    "message_delta",
                    { type: "message_delta", delta: { stop_reason: "tool_use", stop_sequence: null }, usage: { output_tokens: 20 } },
                ],
                ["message_stop", { type: "message_stop" }],
            ]);

            const bytes = new TextEncoder().encode(raw);
            const events = [];
            for (let i = 0; i < bytes.length; i += 17) {
                const slice = bytes.subarray(i, Math.min(i + 17, bytes.length));
                const got = acc.feed(i % 34 === 0 ? slice : new TextDecoder().decode(slice));
                for (const ev of got) {
                    events.push(ev);
                }
            }

            a.expect(acc.done).toBe(true);
            a.expect(events.length).toBeGreaterThan(5);
            const msg = acc.message;
            a.expect(msg.id).toBe("msg_stream_1");
            a.expect(msg.stop_reason).toBe("tool_use");
            a.expect(msg.content[0].type).toBe("thinking");
            a.expect(msg.content[0].thinking).toBe("plan");
            a.expect(msg.content[0].signature).toBe("sig_abc");
            a.expect(msg.content[1].text).toBe("Hello World");
            a.expect(msg.content[2].input).toEqual({ x: 42 });
            a.expect(msg.content[3].input).toEqual({});
            a.expect(msg.content[3].inputError).toBeDefined();
            a.expect(msg.content[3].inputError.raw).toBe("{bad");
            a.expect(Object.keys(msg.content[3])).not.toContain("inputError");
        });

        t.it("throws APIError on error events or malformed SSE data and handles hostile args", (a) => {
            const accErr = new MessageAccumulator();
            a.throws(
                () => accErr.feed('event: error\ndata: {"type":"error","error":{"type":"overloaded_error","message":"busy"}}\n\n'),
                APIError,
            );

            const accBad = new MessageAccumulator();
            a.throws(() => accBad.feed("event: message_start\ndata: 123\n\n"), APIError);

            verify.hostileArgs(a, (arg) => new MessageAccumulator().feed(arg));
            {
                const sse = new TextEncoder().encode(": ping\n\n");
                const feeds = (v) => { try { new MessageAccumulator().feed(v); return "ok"; } catch (e) { return e instanceof TypeError ? "TypeError" : "other"; } };
                a.expect(feeds(sse)).toBe("ok");
                a.expect(feeds(new Int8Array(sse.buffer))).toBe("ok");
                a.expect(feeds(new DataView(sse.buffer))).toBe("ok");
                a.expect(feeds(sse.buffer)).toBe("ok");
                a.expect(feeds(new Int16Array(2))).toBe("TypeError");
                a.expect(feeds(new SharedArrayBuffer(4))).toBe("TypeError");
                a.expect(feeds(new Uint8Array(new SharedArrayBuffer(4)))).toBe("TypeError");
                const det = new ArrayBuffer(4);
                det.transfer();
                a.expect(feeds(det)).toBe("TypeError");
            }
            verify.prototypeIntegrity(a, () => {
                new MessageAccumulator().feed("");
            });
        });
    });
});

// ============================================================================
// ChatCompletionAccumulator
// ============================================================================
m.cls("ChatCompletionAccumulator", (c) => {
    c.fn("feed", (t) => {
        t.it("accumulates split SSE chunks with content, reasoning, tool_calls, and usage", (a) => {
            const acc = new ChatCompletionAccumulator();
            a.expect(acc.completion).toBeNull();
            a.expect(acc.done).toBe(false);

            const raw = encodeSse([
                [
                    null,
                    {
                        id: "chatcmpl-acc",
                        object: "chat.completion.chunk",
                        created: 1700000000,
                        model: "gpt-test",
                        choices: [
                            {
                                index: 0,
                                delta: {
                                    role: "assistant",
                                    content: "Hi ",
                                    reasoning: "step1",
                                    reasoning_content: "rc1",
                                    tool_calls: [
                                        { index: 0, id: "call_1", type: "function", function: { name: "fn", arguments: '{"a":' } },
                                    ],
                                },
                                finish_reason: null,
                            },
                        ],
                    },
                ],
                [
                    null,
                    {
                        id: "chatcmpl-acc",
                        object: "chat.completion.chunk",
                        created: 1700000000,
                        model: "gpt-test",
                        choices: [
                            {
                                index: 0,
                                delta: {
                                    content: "there",
                                    reasoning: "+step2",
                                    tool_calls: [{ index: 0, function: { arguments: "1}" } }],
                                },
                                finish_reason: "tool_calls",
                            },
                        ],
                    },
                ],
                [
                    null,
                    {
                        id: "chatcmpl-acc",
                        object: "chat.completion.chunk",
                        created: 1700000000,
                        model: "gpt-test",
                        choices: [],
                        usage: { prompt_tokens: 4, completion_tokens: 6, total_tokens: 10 },
                    },
                ],
                [null, "[DONE]"],
                [null, '{"ignored":true}'],
            ]);

            const chunks = [];
            for (let i = 0; i < raw.length; i += 23) {
                const part = raw.slice(i, i + 23);
                const got = acc.feed(i % 46 === 0 ? new TextEncoder().encode(part) : part);
                for (const ch of got) {
                    chunks.push(ch);
                }
            }

            a.expect(acc.done).toBe(true);
            a.expect(chunks).toHaveLength(3);
            const comp = acc.completion;
            a.expect(comp.id).toBe("chatcmpl-acc");
            a.expect(comp.object).toBe("chat.completion");
            a.expect(comp.choices[0].message.content).toBe("Hi there");
            a.expect(comp.choices[0].message.reasoning).toBe("step1+step2");
            a.expect(comp.choices[0].message.reasoning_content).toBe("rc1");
            a.expect(comp.choices[0].message.tool_calls[0].id).toBe("call_1");
            a.expect(comp.choices[0].message.tool_calls[0].function.name).toBe("fn");
            a.expect(comp.choices[0].message.tool_calls[0].function.arguments).toBe('{"a":1}');
            a.expect(comp.choices[0].finish_reason).toBe("tool_calls");
            a.expect(comp.usage.total_tokens).toBe(10);
        });

        t.it("throws APIError on stream error objects or bad indices and handles hostile args", (a) => {
            a.throws(
                () => new ChatCompletionAccumulator().feed('data: {"error":{"type":"server_error","message":"boom"}}\n\n'),
                APIError,
            );
            a.throws(() => new ChatCompletionAccumulator().feed("data: [1,2,3]\n\n"), APIError);
            a.throws(
                () =>
                    new ChatCompletionAccumulator().feed(
                        'data: {"id":"x","object":"chat.completion.chunk","created":1,"model":"m","choices":[{"index":2000,"delta":{},"finish_reason":null}]}\n\n',
                    ),
                APIError,
            );
            verify.hostileArgs(a, (arg) => new ChatCompletionAccumulator().feed(arg));
            verify.prototypeIntegrity(a, () => {
                new ChatCompletionAccumulator().feed("");
            });
        });
    });
});

// ============================================================================
// Anthropic
// ============================================================================
m.cls("Anthropic", (c) => {
    c.fn("constructor", (t) => {
        t.it("applies defaults, normalizes baseURL, validates options, and supports close/dispose", (a) => {
            const client = new Anthropic({
                apiKey: "k",
                baseURL: "http://127.0.0.1:9999/",
                apiVersion: "2023-06-01",
                maxRetries: 3,
                timeout: 5000,
                betas: ["beta-a"],
                headers: { "x-default": "1" },
            });
            a.expect(client.baseURL).toBe("http://127.0.0.1:9999");
            a.expect(client.apiVersion).toBe("2023-06-01");
            a.expect(client.maxRetries).toBe(3);
            a.expect(client.timeout).toBe(5000);
            a.expect(client.closed).toBe(false);
            client.close();
            a.expect(client.closed).toBe(true);

            const d = new Anthropic({ apiKey: "k" });
            a.expect(d.apiVersion).toBe("2026-10-21");
            a.expect(d.maxRetries).toBe(2);
            a.expect(d.timeout).toBe(600000);
            d[Symbol.dispose]();
            a.expect(d.closed).toBe(true);

            const d2 = new Anthropic({ apiKey: "k" });
            d2.dispose();
            a.expect(d2.closed).toBe(true);

            verify.rejectsAll(
                a,
                (opts) => new Anthropic(opts),
                [
                    { unknownOpt: 1 },
                    { baseURL: "http://127.0.0.1:8080/v1?x=1" },
                    { maxRetries: -1 },
                    { maxRetries: 11 },
                    { timeout: 0 },
                    { timeout: 999999999 },
                ],
            );
            verify.hostileArgs(a, (arg) => new Anthropic(arg));
            verify.prototypeIntegrity(a, () => {
                const tmp = new Anthropic({ apiKey: "k" });
                tmp.close();
            });
        });
    });

    c.fn("messages", (t) => {
        t.it("supports messages.create, authToken, retries, AbortSignal, countTokens, and validation", async (a) => {
            const srv = createMockServer();
            try {
                using client = new Anthropic({
                    apiKey: "sk-test",
                    baseURL: srv.base,
                    betas: ["b1"],
                    headers: { "x-client": "yes" },
                });

                const msg = await client.messages.create(
                    { model: "claude-test", max_tokens: 64, messages: [{ role: "user", content: "hi" }] },
                    { betas: ["b2"], headers: { "x-req": "r1" }, timeout: 5000, maxRetries: 1 },
                );
                a.expect(msg.id).toBe("msg_1");
                a.expect(msg.content[0].text).toBe("ok-anthropic");
                const lastReq = srv.requests[srv.requests.length - 1];
                a.expect(lastReq.headers["x-api-key"]).toBe("sk-test");
                a.expect(lastReq.headers["anthropic-version"]).toBe("2026-10-21");
                a.expect(lastReq.headers["anthropic-beta"]).toBe("b1,b2");
                a.expect(lastReq.headers["x-client"]).toBe("yes");
                a.expect(lastReq.headers["x-req"]).toBe("r1");

                // authToken sends Authorization: Bearer
                using bearerClient = new Anthropic({ authToken: "tok-123", baseURL: srv.base });
                await bearerClient.messages.create({
                    model: "claude-test",
                    max_tokens: 32,
                    messages: [{ role: "user", content: "hi" }],
                });
                const bearerReq = srv.requests[srv.requests.length - 1];
                a.expect(bearerReq.headers["authorization"]).toBe("Bearer tok-123");

                // Retry on 429
                srv.resetRetries();
                const retried = await client.messages.create({
                    model: "retry-once",
                    max_tokens: 32,
                    messages: [{ role: "user", content: "retry" }],
                });
                a.expect(retried.id).toBe("msg_1");

                // 400 surfaces as APIError
                let err400 = null;
                try {
                    await client.messages.create({
                        model: "err-400",
                        max_tokens: 32,
                        messages: [{ role: "user", content: "bad" }],
                    });
                } catch (e) {
                    err400 = e;
                }
                a.expect(err400).toBeInstanceOf(APIError);
                a.expect(err400.status).toBe(400);
                a.expect(err400.type).toBe("invalid_request_error");
                a.expect(err400.requestId).toBe("req_body_400");

                // Pre-aborted AbortSignal rejects with APIError type "aborted"
                const ac = new AbortController();
                ac.abort();
                let errAbort = null;
                try {
                    await client.messages.create(
                        { model: "claude-test", max_tokens: 32, messages: [{ role: "user", content: "x" }] },
                        { signal: ac.signal },
                    );
                } catch (e) {
                    errAbort = e;
                }
                a.expect(errAbort).toBeInstanceOf(APIError);
                a.expect(errAbort.status).toBe(0);
                a.expect(errAbort.type).toBe("aborted");
                a.expect(errAbort.retryable).toBe(false);

                // countTokens does not require max_tokens
                const tok = await client.messages.countTokens({
                    model: "claude-test",
                    messages: [{ role: "user", content: "count me" }],
                });
                a.expect(tok.input_tokens).toBe(77);

                // Validation errors
                await a.rejects(() => client.messages.create({ max_tokens: 10, messages: [] }), TypeError);
                await a.rejects(() => client.messages.create({ model: "m", messages: [] }), TypeError);
                await a.rejects(
                    () => client.messages.create({ model: "m", max_tokens: 10, messages: [], stream: true }),
                    TypeError,
                );
            } finally {
                srv.app.close();
            }
        });

        t.it("supports messages.stream (MessageStream async iterator, finalMessage, finalText, and errors)", async (a) => {
            a.throws(() => new MessageStream(), TypeError);
            const srv = createMockServer();
            try {
                using client = new Anthropic({ apiKey: "sk-test", baseURL: srv.base });

                // Iterate events via for-await
                using s1 = client.messages.stream({
                    model: "claude-test",
                    max_tokens: 64,
                    messages: [{ role: "user", content: "hi" }],
                });
                a.expect(s1.status).toBeNull();
                a.expect(s1.requestId).toBeNull();
                a.expect(s1.message).toBeNull();
                a.expect(s1.closed).toBe(false);

                const types = [];
                for await (const ev of s1) {
                    types.push(ev.type);
                }
                a.expect(types).toContain("message_start");
                a.expect(types).toContain("message_stop");
                a.expect(s1.status).toBe(200);
                a.expect(s1.requestId).toBe("req_stream_1");
                a.expect(s1.message.content[1].text).toBe("Hello Claude");

                // finalMessage and finalText
                const s2 = client.messages.stream({
                    model: "claude-test",
                    max_tokens: 64,
                    messages: [{ role: "user", content: "hi" }],
                });
                const fm = await s2.finalMessage();
                a.expect(fm.stop_reason).toBe("end_turn");
                s2.close();
                a.expect(s2.closed).toBe(true);

                const s3 = client.messages.stream({
                    model: "claude-test",
                    max_tokens: 64,
                    messages: [{ role: "user", content: "hi" }],
                });
                a.expect(await s3.finalText()).toBe("Hello Claude");
                s3.dispose();
                a.expect(s3.closed).toBe(true);

                // Early return() closes stream
                const s4 = client.messages.stream({
                    model: "claude-test",
                    max_tokens: 64,
                    messages: [{ role: "user", content: "hi" }],
                });
                const first = await s4.next();
                a.expect(first.done).toBe(false);
                const ret = await s4.return();
                a.expect(ret.done).toBe(true);
                const afterRet = await s4.next();
                a.expect(afterRet.done).toBe(true);
                s4.close();
                a.expect(s4.closed).toBe(true);

                // Mid-stream error event and early EOF reject with APIError
                await a.rejects(
                    () =>
                        client.messages
                            .stream({ model: "stream-err", max_tokens: 16, messages: [{ role: "user", content: "x" }] })
                            .finalMessage(),
                    APIError,
                );
                await a.rejects(
                    () =>
                        client.messages
                            .stream({ model: "stream-eof", max_tokens: 16, messages: [{ role: "user", content: "x" }] })
                            .finalMessage(),
                    APIError,
                );
            } finally {
                srv.app.close();
            }
        });

        t.it("supports messages.batches (create, retrieve, list, cancel, delete, results / BatchResults)", async (a) => {
            a.throws(() => new BatchResults(), TypeError);
            const srv = createMockServer();
            try {
                using client = new Anthropic({ apiKey: "sk-test", baseURL: srv.base });

                const created = await client.messages.batches.create({
                    requests: [
                        {
                            custom_id: "req-1",
                            params: { model: "claude-test", max_tokens: 32, messages: [{ role: "user", content: "hi" }] },
                        },
                    ],
                });
                a.expect(created.id).toBe("msgbatch_1");
                a.expect(created.processing_status).toBe("in_progress");

                const retrieved = await client.messages.batches.retrieve("msgbatch_1");
                a.expect(retrieved.id).toBe("msgbatch_1");

                const listed = await client.messages.batches.list({ limit: 5 });
                a.expect(listed.data).toHaveLength(1);
                a.expect(listed.has_more).toBe(false);

                const canceled = await client.messages.batches.cancel("msgbatch_1");
                a.expect(canceled.processing_status).toBe("canceling");

                const deleted = await client.messages.batches.delete("msgbatch_1");
                a.expect(deleted.type).toBe("message_batch_deleted");

                // BatchResults async iteration
                using br = client.messages.batches.results("msgbatch_1");
                a.expect(br.status).toBeNull();
                a.expect(br.requestId).toBeNull();
                const items = [];
                for await (const row of br) {
                    items.push(row);
                }
                a.expect(br.status).toBe(200);
                a.expect(br.requestId).toBe("req_batch_res");
                a.expect(items).toHaveLength(2);
                a.expect(items[0].custom_id).toBe("req-1");
                a.expect(items[0].result.type).toBe("succeeded");
                a.expect(items[1].result.type).toBe("canceled");

                const br2 = client.messages.batches.results("msgbatch_1");
                const rDone = await br2.return();
                a.expect(rDone.done).toBe(true);
                br2.dispose();
                a.expect(br2.closed).toBe(true);

                // Validation
                await a.rejects(() => client.messages.batches.create({ requests: [] }), RangeError);
                await a.rejects(
                    () => client.messages.batches.create({ requests: [{ custom_id: "", params: {} }] }),
                    TypeError,
                );
                await a.rejects(() => client.messages.batches.retrieve(""), TypeError);
                a.throws(() => client.messages.batches.results(""), TypeError);
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("files", (t) => {
        t.it("supports upload, list, retrieveMetadata, download, delete, and input validation", async (a) => {
            const srv = createMockServer();
            try {
                using client = new Anthropic({ apiKey: "sk-test", baseURL: srv.base });

                const uploaded = await client.files.upload({
                    data: "hello",
                    filename: "note.txt",
                    mimeType: "text/plain",
                    expiresInSeconds: 3600,
                });
                a.expect(uploaded.id).toBe("file_1");
                a.expect(uploaded.filename).toBe("note.txt");

                for (const ok of [new Uint8Array([104, 105]), new Int16Array([0x6968]), new DataView(new Uint8Array([104, 105]).buffer), new Uint8Array([104, 105]).buffer]) {
                    const up = await client.files.upload({ data: ok, filename: "k.bin" });
                    a.expect(up.id).toBe("file_1");
                }
                for (const bad of [new SharedArrayBuffer(4), new Uint8Array(new SharedArrayBuffer(4)), {}, 5]) {
                    await a.rejects(() => client.files.upload({ data: bad, filename: "k.bin" }), TypeError);
                }
                const listed = await client.files.list({ limit: 10 });
                a.expect(listed.data).toHaveLength(1);
                a.expect(listed.next_page).toBeNull();

                const meta = await client.files.retrieveMetadata("file_1");
                a.expect(meta.id).toBe("file_1");

                const content = await client.files.download("file_1");
                a.expect(content).toBeInstanceOf(Uint8Array);
                a.expect(new TextDecoder().decode(content)).toBe("hello");

                const del = await client.files.delete("file_1");
                a.expect(del.type).toBe("file_deleted");

                // Validation before I/O
                await a.rejects(() => client.files.upload({ data: "x", filename: "bad/name.txt" }), TypeError);
                await a.rejects(
                    () => client.files.upload({ data: "x", filename: "ok.txt", expiresInSeconds: 60 }),
                    RangeError,
                );
                await a.rejects(
                    () => client.files.upload({ data: "x", filename: "ok.txt", unknownKey: 1 }),
                    TypeError,
                );
                await a.rejects(
                    () => client.files.list({ ids: Array.from({ length: 101 }, (_, i) => "f_" + i) }),
                    RangeError,
                );
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("models", (t) => {
        t.it("lists and retrieves models", async (a) => {
            const srv = createMockServer();
            try {
                using client = new Anthropic({ apiKey: "sk-test", baseURL: srv.base });
                const list = await client.models.list({ limit: 5 });
                a.expect(list.data[0].id).toBe("model-alpha");
                const info = await client.models.retrieve("model-alpha");
                a.expect(info.id).toBe("model-alpha");
            } finally {
                srv.app.close();
            }
        });
    });
});

// ============================================================================
// OpenAI
// ============================================================================
m.cls("OpenAI", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates options, normalizes baseURL, and supports close/dispose", (a) => {
            const client = new OpenAI({
                apiKey: "sk-oai",
                baseURL: "http://127.0.0.1:9999/v1/",
                organization: "org-1",
                project: "proj-1",
                allowNoAuth: false,
                maxRetries: 1,
                timeout: 4000,
                headers: { "x-oai": "1" },
            });
            a.expect(client.baseURL).toBe("http://127.0.0.1:9999/v1");
            a.expect(client.maxRetries).toBe(1);
            a.expect(client.timeout).toBe(4000);
            a.expect(client.closed).toBe(false);
            client.close();
            a.expect(client.closed).toBe(true);

            const d = new OpenAI({ apiKey: "k" });
            d[Symbol.dispose]();
            a.expect(d.closed).toBe(true);

            verify.rejectsAll(
                a,
                (opts) => new OpenAI(opts),
                [
                    { unknownOpt: 1 },
                    { baseURL: "http://127.0.0.1:8080/v1?q=1" },
                    { allowNoAuth: "yes" },
                    { maxRetries: 12 },
                    { timeout: 0 },
                ],
            );
            verify.hostileArgs(a, (arg) => new OpenAI(arg));
            verify.prototypeIntegrity(a, () => {
                const tmp = new OpenAI({ apiKey: "k" });
                tmp.close();
            });
        });
    });

    c.fn("chat", (t) => {
        t.it("supports chat.completions.create, loopback no-auth, org/project headers, and validation", async (a) => {
            const srv = createMockServer();
            const baseV1 = srv.base + "/v1";
            try {
                using client = new OpenAI({
                    apiKey: "sk-oai",
                    baseURL: baseV1,
                    organization: "org-test",
                    project: "proj-test",
                });

                const res = await client.chat.completions.create(
                    { model: "gpt-test", messages: [{ role: "user", content: "hi" }] },
                    { headers: { "x-extra": "v" }, maxRetries: 1, timeout: 5000 },
                );
                a.expect(res.id).toBe("chatcmpl-1");
                a.expect(res.choices[0].message.content).toBe("ok-openai");
                const req = srv.requests[srv.requests.length - 1];
                a.expect(req.headers["authorization"]).toBe("Bearer sk-oai");
                a.expect(req.headers["openai-organization"]).toBe("org-test");
                a.expect(req.headers["openai-project"]).toBe("proj-test");
                a.expect(req.headers["x-extra"]).toBe("v");

                // Loopback allowNoAuth omits Authorization
                using localClient = new OpenAI({ baseURL: baseV1, allowNoAuth: true });
                await localClient.chat.completions.create({
                    model: "local-llm",
                    messages: [{ role: "user", content: "hi" }],
                });
                const localReq = srv.requests[srv.requests.length - 1];
                a.expect("authorization" in localReq.headers).toBe(false);

                // Validation: betas key is TypeError on OpenAIRequestOptions; stream: true is TypeError
                await a.rejects(
                    () =>
                        client.chat.completions.create(
                            { model: "gpt-test", messages: [{ role: "user", content: "hi" }] },
                            { betas: ["nope"] },
                        ),
                    TypeError,
                );
                await a.rejects(
                    () => client.chat.completions.create({ model: "gpt-test", messages: [], stream: true }),
                    TypeError,
                );
            } finally {
                srv.app.close();
            }
        });

        t.it("supports chat.completions.stream (ChatCompletionStream iterator, finalChatCompletion, finalContent)", async (a) => {
            a.throws(() => new ChatCompletionStream(), TypeError);
            const srv = createMockServer();
            const baseV1 = srv.base + "/v1";
            try {
                using client = new OpenAI({ apiKey: "sk-oai", baseURL: baseV1 });

                using st = client.chat.completions.stream({
                    model: "gpt-test",
                    messages: [{ role: "user", content: "hi" }],
                });
                a.expect(st.status).toBeNull();
                a.expect(st.requestId).toBeNull();
                a.expect(st.completion).toBeNull();
                const chunks = [];
                for await (const ch of st) {
                    chunks.push(ch);
                }
                a.expect(chunks).toHaveLength(3);
                a.expect(st.status).toBe(200);
                a.expect(st.requestId).toBe("oai_stream_1");
                a.expect(st.completion.choices[0].message.content).toBe("Hello!");
                a.expect(st.completion.usage.total_tokens).toBe(7);

                const st2 = client.chat.completions.stream({
                    model: "gpt-test",
                    messages: [{ role: "user", content: "hi" }],
                });
                const comp = await st2.finalChatCompletion();
                a.expect(comp.choices[0].message.content).toBe("Hello!");
                st2.close();
                a.expect(st2.closed).toBe(true);

                const st3 = client.chat.completions.stream({
                    model: "gpt-test",
                    messages: [{ role: "user", content: "hi" }],
                });
                a.expect(await st3.finalContent()).toBe("Hello!");
                st3.dispose();
                a.expect(st3.closed).toBe(true);

                const st4 = client.chat.completions.stream({
                    model: "gpt-test",
                    messages: [{ role: "user", content: "hi" }],
                });
                const r1 = await st4.next();
                a.expect(r1.done).toBe(false);
                const rDone = await st4.return();
                a.expect(rDone.done).toBe(true);
                st4.close();
                a.expect(st4.closed).toBe(true);
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("models", (t) => {
        t.it("lists and retrieves models and validates id", async (a) => {
            const srv = createMockServer();
            try {
                using client = new OpenAI({ apiKey: "sk-oai", baseURL: srv.base + "/v1" });
                const list = await client.models.list();
                a.expect(list.data[0].id).toBe("model-alpha");
                const one = await client.models.retrieve("model-alpha");
                a.expect(one.id).toBe("model-alpha");
                await a.rejects(() => client.models.retrieve(""), TypeError);
            } finally {
                srv.app.close();
            }
        });
    });

    c.fn("embeddings", (t) => {
        t.it("decodes default base64 to Float32Array, passes explicit float/base64, and rejects bad data", async (a) => {
            const srv = createMockServer();
            try {
                using client = new OpenAI({ apiKey: "sk-oai", baseURL: srv.base + "/v1" });

                const def = await client.embeddings.create({ model: "text-emb", input: "hello" });
                a.expect(def.data[0].embedding).toBeInstanceOf(Float32Array);
                a.expect(def.data[0].embedding[0]).toBe(1.5);
                a.expect(def.data[0].embedding[1]).toBe(-2.25);
                a.expect(def.data[0].embedding[2]).toBe(0.5);

                const flt = await client.embeddings.create({
                    model: "text-emb",
                    input: "hello",
                    encoding_format: "float",
                });
                a.expect(Array.isArray(flt.data[0].embedding)).toBe(true);
                a.expect(flt.data[0].embedding).toEqual([1.5, -2.25, 0.5]);

                const b64 = await client.embeddings.create({
                    model: "text-emb",
                    input: "hello",
                    encoding_format: "base64",
                });
                a.expect(typeof b64.data[0].embedding).toBe("string");

                await a.rejects(() => client.embeddings.create({ model: "bad-emb", input: "x" }), APIError);
                await a.rejects(() => client.embeddings.create({ model: "", input: "x" }), TypeError);
            } finally {
                srv.app.close();
            }
        });
    });
});

// ============================================================================
// MCPServer
// ============================================================================
m.cls("MCPServer", (c) => {
    c.fn("handleMessage", (t) => {
        t.it("registers tool/resource/prompt and dispatches JSON-RPC 2.0 requests and notifications", async (a) => {
            using srv = new MCPServer({ name: "spec-mcp", version: "1.0.0", instructions: "Use tools." });
            const chained = srv
                .tool("mul", {
                    description: "Multiply two numbers",
                    inputSchema: { type: "object", properties: { a: { type: "number" }, b: { type: "number" } } },
                    handler: async (args) => ({ product: args.a * args.b }),
                })
                .tool("fail", {
                    description: "Always fails",
                    inputSchema: { type: "object" },
                    handler: () => {
                        throw new Error("tool failed");
                    },
                })
                .resource("mem://txt", {
                    name: "TextRes",
                    description: "Plain text",
                    mimeType: "text/plain",
                    read: () => "hello-text",
                })
                .resource("mem://bin", {
                    name: "BinRes",
                    mimeType: "application/octet-stream",
                    read: () => new Uint8Array([10, 20, 30]),
                })
                .prompt("greet", {
                    description: "Greeting",
                    arguments: [{ name: "who", description: "Target", required: true }],
                    get: (args) => "Hello " + (args.who || "world"),
                });
            a.expect(chained).toBe(srv);

            const init = JSON.parse(
                await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 1, method: "initialize", params: {} })),
            );
            a.expect(init.result.serverInfo.name).toBe("spec-mcp");
            a.expect(init.result.instructions).toBe("Use tools.");

            const notif = await srv.handleMessage(
                JSON.stringify({ jsonrpc: "2.0", method: "notifications/initialized" }),
            );
            a.expect(notif).toBeNull();

            const ping = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 2, method: "ping" })));
            a.expect(ping.id).toBe(2);

            const tl = JSON.parse(
                await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 3, method: "tools/list" })),
            );
            a.expect(tl.result.tools).toHaveLength(2);

            const tc = JSON.parse(
                await srv.handleMessage(
                    JSON.stringify({ jsonrpc: "2.0", id: 4, method: "tools/call", params: { name: "mul", arguments: { a: 6, b: 7 } } }),
                ),
            );
            a.expect(tc.result.isError).toBe(false);
            a.expect(JSON.parse(tc.result.content[0].text).product).toBe(42);

            const tcFail = JSON.parse(
                await srv.handleMessage(
                    JSON.stringify({ jsonrpc: "2.0", id: 5, method: "tools/call", params: { name: "fail", arguments: {} } }),
                ),
            );
            a.expect(tcFail.result.isError).toBe(true);

            const rl = JSON.parse(
                await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 6, method: "resources/list" })),
            );
            a.expect(rl.result.resources).toHaveLength(2);

            const rrTxt = JSON.parse(
                await srv.handleMessage(
                    JSON.stringify({ jsonrpc: "2.0", id: 7, method: "resources/read", params: { uri: "mem://txt" } }),
                ),
            );
            a.expect(rrTxt.result.contents[0].text).toBe("hello-text");

            const rrBin = JSON.parse(
                await srv.handleMessage(
                    JSON.stringify({ jsonrpc: "2.0", id: 8, method: "resources/read", params: { uri: "mem://bin" } }),
                ),
            );
            a.expect(typeof rrBin.result.contents[0].blob).toBe("string");

            const pl = JSON.parse(
                await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 9, method: "prompts/list" })),
            );
            a.expect(pl.result.prompts).toHaveLength(1);

            const pg = JSON.parse(
                await srv.handleMessage(
                    JSON.stringify({ jsonrpc: "2.0", id: 10, method: "prompts/get", params: { name: "greet", arguments: { who: "Dyna" } } }),
                ),
            );
            a.expect(pg.result.messages[0].content.text).toBe("Hello Dyna");

            // Invalid JSON -> parse error -32700; unknown method -> -32601
            const badJson = JSON.parse(await srv.handleMessage("{broken"));
            a.expect(badJson.error.code).toBe(-32700);
            const badMethod = JSON.parse(
                await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 11, method: "no/such" })),
            );
            a.expect(badMethod.error.code).toBe(-32601);

            srv.close();
            a.expect(srv.closed).toBe(true);
            await a.rejects(() => srv.handleMessage("{}"), TypeError);
        });

        t.it("validates constructor options and handles hostile arguments", (a) => {
            verify.rejectsAll(
                a,
                (opts) => new MCPServer(opts),
                [null, undefined, {}, { name: "x" }, { version: "1" }, { name: "x", version: "1", bogus: true }],
            );
            verify.hostileArgs(a, (arg) => new MCPServer(arg));
            verify.prototypeIntegrity(a, () => {
                const s = new MCPServer({ name: "p", version: "1" });
                s.dispose();
            });
        });
    });
});

// ============================================================================
// MCPClient
// ============================================================================
m.cls("MCPClient", (c) => {
    c.fn("connect", (t) => {
        t.it("communicates end-to-end over loopback HTTP transport", async (a) => {
            const mcpSrv = new MCPServer({ name: "http-srv", version: "1.0.0" })
                .tool("echo", {
                    description: "Echo",
                    inputSchema: { type: "object", properties: { msg: { type: "string" } } },
                    handler: (args) => String(args.msg || ""),
                })
                .resource("doc://a", {
                    name: "DocA",
                    mimeType: "text/plain",
                    read: () => "doc-body",
                })
                .prompt("hi", {
                    description: "Say hi",
                    get: (args) => "Hi " + (args.who || "all"),
                });

            const app = new App({ port: 0, host: "127.0.0.1" });
            app.post("/mcp", async (req) => {
                const out = await mcpSrv.handleMessage(req.body);
                if (out === null) {
                    return { status: 202, body: "" };
                }
                return { status: 200, contentType: "application/json", body: out };
            });
            app.del("/mcp", () => ({ status: 204, body: "" }));
            app.start();

            try {
                await using client = new MCPClient(
                    { url: "http://127.0.0.1:" + app.port + "/mcp", headers: { "x-test": "1" } },
                    { name: "spec-client", version: "0.1.0", timeoutMs: 5000 },
                );
                a.expect(client.closed).toBe(false);
                const init = await client.connect();
                a.expect(init.serverInfo.name).toBe("http-srv");
                await client.ping();

                const tools = await client.listTools();
                a.expect(tools).toHaveLength(1);
                a.expect(tools[0].name).toBe("echo");

                const res = await client.callTool("echo", { msg: "pong" });
                a.expect(res.content[0].text).toBe("pong");

                const resources = await client.listResources();
                a.expect(resources[0].uri).toBe("doc://a");

                const content = await client.readResource("doc://a");
                a.expect(content.text).toBe("doc-body");

                const prompts = await client.listPrompts();
                a.expect(prompts[0].name).toBe("hi");

                const promptRes = await client.getPrompt("hi", { who: "Spec" });
                a.expect(promptRes.messages[0].content.text).toBe("Hi Spec");

                await client.close();
                a.expect(client.closed).toBe(true);
            } finally {
                app.close();
                mcpSrv.close();
            }
        });

        t.it("communicates end-to-end over stdio child process transport (serveStdio)", async (a) => {
            const tmpDir = file.makeTempDir("mcp_fn_spec_");
            const scriptPath = tmpDir + "/srv.js";
            file.writeFile(
                scriptPath,
                [
                    'import { MCPServer } from "dyna:llm";',
                    'import { getEnv } from "dyna:sys";',
                    'const srv = new MCPServer({ name: "stdio-spec", version: "2.0.0" })',
                    '  .tool("tag", { description: "Tag", inputSchema: { type: "object" }, handler: (x) => (getEnv("SPEC_TAG") || "") + ":" + (x.v || "") })',
                    '  .resource("stdio://r", { name: "R", mimeType: "text/plain", read: () => "stdio-ok" })',
                    '  .prompt("p", { description: "P", get: () => "prompt-ok" });',
                    "await srv.serveStdio();",
                ].join("\n"),
            );
            try {
                const exe = sys.args()[0];
                await using client = new MCPClient(
                    { command: exe, args: [scriptPath], env: { SPEC_TAG: "ok" }, cwd: sys.cwd() },
                    { name: "stdio-cli", version: "0.1.0", timeoutMs: 5000 },
                );
                const init = await client.connect();
                a.expect(init.serverInfo.name).toBe("stdio-spec");
                await client.ping();
                const tr = await client.callTool("tag", { v: "42" });
                a.expect(tr.content[0].text).toBe("ok:42");
                const rc = await client.readResource("stdio://r");
                a.expect(rc.text).toBe("stdio-ok");
                const pr = await client.getPrompt("p");
                a.expect(pr.messages[0].content.text).toBe("prompt-ok");
            } finally {
                try {
                    file.remove(scriptPath);
                } catch {}
                try {
                    file.removeDir(tmpDir);
                } catch {}
            }
        });

        t.it("validates transport and options and handles hostile arguments", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new MCPClient(arg),
                [null, undefined, {}, { url: "" }, { command: "" }],
            );
            verify.rejectsAll(
                a,
                (opts) => new MCPClient({ url: "http://127.0.0.1:9999/mcp" }, opts),
                [{ unknownOpt: true }, { timeoutMs: 0 }, { timeoutMs: -1 }],
            );
            verify.hostileArgs(a, (arg) => new MCPClient(arg));
            verify.prototypeIntegrity(a, () => {
                const c = new MCPClient({ url: "http://127.0.0.1:9999/mcp" });
                c.dispose();
            });
        });
    });
});

await m.run();
