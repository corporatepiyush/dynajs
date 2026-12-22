// covers: contract dyna:llm.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as LLM from "dyna:llm";
import * as F from "dyna:file";

const t = suite("llm-parametric");
const tr = createTracker("llm");
let tmpDir = null;

t.before(() => {
    tmpDir = F.makeTempDir("dyna-param-llm-");
});

t.after(() => {
    if (tmpDir) {
        try { F.removeAll(tmpDir); } catch (_) {}
        tmpDir = null;
    }
});

function buildAnthropicSSE(textParts, toolJson) {
    const events = [
        ["message_start", { type: "message_start", message: { id: "msg_1", type: "message", role: "assistant", model: "claude-test", content: [], stop_reason: null, stop_sequence: null, usage: { input_tokens: 12, output_tokens: 0 } } }],
        ["content_block_start", { type: "content_block_start", index: 0, content_block: { type: "thinking", thinking: "" } }],
        ["content_block_delta", { type: "content_block_delta", index: 0, delta: { type: "thinking_delta", thinking: "plan..." } }],
        ["content_block_delta", { type: "content_block_delta", index: 0, delta: { type: "signature_delta", signature: "sig123" } }],
        ["content_block_stop", { type: "content_block_stop", index: 0 }],
        ["content_block_start", { type: "content_block_start", index: 1, content_block: { type: "text", text: "" } }],
        ...textParts.map((p) => ["content_block_delta", { type: "content_block_delta", index: 1, delta: { type: "text_delta", text: p } }]),
        ["content_block_stop", { type: "content_block_stop", index: 1 }],
        ["ping", { type: "ping" }],
        ["content_block_start", { type: "content_block_start", index: 2, content_block: { type: "tool_use", id: "tu_1", name: "calc", input: {} } }],
        ["content_block_delta", { type: "content_block_delta", index: 2, delta: { type: "input_json_delta", partial_json: toolJson } }],
        ["content_block_stop", { type: "content_block_stop", index: 2 }],
        ["message_delta", { type: "message_delta", delta: { stop_reason: "tool_use", stop_sequence: null }, usage: { output_tokens: 25 } }],
        ["message_stop", { type: "message_stop" }]
    ];
    return events.map(([ev, data]) => `event: ${ev}\ndata: ${JSON.stringify(data)}\n\n`).join("");
}

function buildOpenAISSE(textParts, argsParts) {
    const chunks = [
        { id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [{ index: 0, delta: { role: "assistant", reasoning: "hmm" }, finish_reason: null }] },
        ...textParts.map((p) => ({ id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [{ index: 0, delta: { content: p }, finish_reason: null }] })),
        { id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [{ index: 0, delta: { tool_calls: [{ index: 0, id: "call_1", type: "function", function: { name: "sum", arguments: "" } }] }, finish_reason: null }] },
        ...argsParts.map((p) => ({ id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [{ index: 0, delta: { tool_calls: [{ index: 0, function: { arguments: p } }] }, finish_reason: null }] })),
        { id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [{ index: 0, delta: {}, finish_reason: "tool_calls" }] },
        { id: "cmpl_1", object: "chat.completion.chunk", created: 1700000000, model: "gpt-test", choices: [], usage: { prompt_tokens: 10, completion_tokens: 15, total_tokens: 25 } }
    ];
    return chunks.map((c) => `data: ${JSON.stringify(c)}\n\n`).join("") + "data: [DONE]\n\n";
}

t.test("MessageAccumulator and ChatCompletionAccumulator parametric chunk-split sweeps", (a) => {
    const rng = makeRng(1001);
    const sseA = buildAnthropicSSE(["Hello", ", ", "world!"], "{\"x\":42}");
    const sseABytes = new TextEncoder().encode(sseA);
    const sseO = buildOpenAISSE(["Hi", " there"], ["{\"a\":", "1,\"b\":2}"]);
    const sseOBytes = new TextEncoder().encode(sseO);

    const iters = sanScale(120, 45);
    for (let i = 0; i < iters; i++) {
        const accA = new LLM.MessageAccumulator();
        a.eq(accA.message, null);
        a.eq(accA.done, false);
        let pos = 0;
        let evCount = 0;
        while (pos < sseABytes.length) {
            const step = i === 0 ? 1 : (1 + rng.int(40));
            const evs = i % 2 === 0
                ? accA.feed(sseABytes.subarray(pos, pos + step))
                : accA.feed(sseA.slice(pos, pos + step));
            evCount += evs.length;
            pos += step;
        }
        a.eq(accA.done, true);
        a.ok(evCount >= 10);
        const m = accA.message;
        a.eq(m.id, "msg_1");
        a.eq(m.stop_reason, "tool_use");
        a.eq(m.content[0].thinking, "plan...");
        a.eq(m.content[0].signature, "sig123");
        a.eq(m.content[1].text, "Hello, world!");
        a.deep(m.content[2].input, { x: 42 });

        const accO = new LLM.ChatCompletionAccumulator();
        a.eq(accO.completion, null);
        a.eq(accO.done, false);
        pos = 0;
        while (pos < sseOBytes.length) {
            const step = i === 0 ? 1 : (1 + rng.int(40));
            accO.feed(i % 2 === 0 ? sseOBytes.subarray(pos, pos + step) : sseO.slice(pos, pos + step));
            pos += step;
        }
        a.eq(accO.done, true);
        a.eq(accO.feed("data: {\"ignored\":true}\n\n").length, 0);
        const comp = accO.completion;
        a.eq(comp.id, "cmpl_1");
        a.eq(comp.choices[0].message.content, "Hi there");
        a.eq(comp.choices[0].message.reasoning, "hmm");
        a.eq(comp.choices[0].message.tool_calls[0].function.arguments, "{\"a\":1,\"b\":2}");
        a.eq(comp.usage.total_tokens, 25);
        tr.hitN("random", 3, "accumulators");
    }

    const badToolAcc = new LLM.MessageAccumulator();
    badToolAcc.feed(buildAnthropicSSE(["ok"], "{not-json"));
    a.deep(badToolAcc.message.content[2].input, {});
    a.ok(badToolAcc.message.content[2].inputError && badToolAcc.message.content[2].inputError.raw === "{not-json");

    const errAccA = new LLM.MessageAccumulator();
    a.throws(() => errAccA.feed("event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"busy\"}}\n\n"), LLM.APIError);

    const errAccO = new LLM.ChatCompletionAccumulator();
    a.throws(() => errAccO.feed("data: {\"error\":{\"message\":\"bad\",\"type\":\"server_error\"}}\n\n"), LLM.APIError);

    const badIdxAcc = new LLM.ChatCompletionAccumulator();
    a.throws(() => badIdxAcc.feed("data: {\"id\":\"1\",\"object\":\"chat.completion.chunk\",\"created\":1,\"model\":\"m\",\"choices\":[{\"index\":2000,\"delta\":{},\"finish_reason\":null}]}\n\n"), LLM.APIError);
    tr.hitN("error", 10, "accumulator.errors");
});

t.test("APIError, Anthropic and OpenAI constructors and pre-I/O validation", async (a) => {
    const statuses = [
        [400, "invalid_request_error", false],
        [401, "authentication_error", false],
        [404, "not_found_error", false],
        [408, "api_error", true],
        [409, "api_error", true],
        [429, "rate_limit_error", true],
        [500, "api_error", true],
        [529, "overloaded_error", true],
        [0, "connection_error", true],
        [0, "aborted", false]
    ];
    for (const [status, type, retryable] of statuses) {
        const e = new LLM.APIError("boom", { status, type, requestId: "req_1", retryAfterMs: 500, headers: { "x-a": "1" }, body: { ok: false } });
        a.ok(e instanceof Error);
        a.eq(e.status, status);
        a.eq(e.type, type);
        a.eq(e.requestId, "req_1");
        a.eq(e.retryAfterMs, 500);
        a.eq(e.retryable, retryable);
        a.deep(e.body, { ok: false });
        tr.hit("edge", "APIError:" + status);
    }

    const ant = new LLM.Anthropic({ apiKey: "k-test", baseURL: "http://127.0.0.1:9/", apiVersion: "2023-06-01", maxRetries: 0, timeout: 1000, betas: ["b1"] });
    a.eq(ant.baseURL, "http://127.0.0.1:9");
    a.eq(ant.apiVersion, "2023-06-01");
    a.eq(ant.maxRetries, 0);
    a.eq(ant.timeout, 1000);
    a.eq(ant.closed, false);

    a.throws(() => new LLM.Anthropic({ bogus: 1 }), TypeError);
    a.throws(() => new LLM.Anthropic({ baseURL: "http://127.0.0.1:9/?x=1" }), TypeError);
    a.throws(() => new LLM.Anthropic({ maxRetries: 99 }), RangeError);
    a.throws(() => new LLM.Anthropic({ timeout: 0 }), RangeError);

    await a.rejects(ant.messages.create({ model: "", max_tokens: 10, messages: [] }), TypeError);
    await a.rejects(ant.messages.create({ model: "m", max_tokens: 10, messages: [], stream: true }), TypeError);
    await a.rejects(ant.messages.batches.create({ requests: [] }), RangeError);
    await a.rejects(ant.messages.batches.create({ requests: [{ custom_id: "", params: { model: "m", max_tokens: 1, messages: [] } }] }), TypeError);
    await a.rejects(ant.messages.batches.retrieve(""), TypeError);
    a.throws(() => ant.messages.batches.results(""), TypeError);
    await a.rejects(ant.files.upload({ data: "hi", filename: "bad/name.txt" }), TypeError);
    await a.rejects(ant.files.upload({ data: "hi", filename: "ok.txt", expiresInSeconds: 10 }), RangeError);
    await a.rejects(ant.files.upload({ data: "hi", filename: "ok.txt", bogus: 1 }), TypeError);

    const ac = new AbortController();
    ac.abort();
    let abortErr = null;
    try { await ant.models.list(undefined, { signal: ac.signal }); } catch (e) { abortErr = e; }
    a.ok(abortErr instanceof LLM.APIError);
    a.eq(abortErr.type, "aborted");
    a.eq(abortErr.retryable, false);

    a.throws(() => ant.messages.stream({ model: "m", max_tokens: 10, messages: [{ role: "user", content: "hi" }] }, { signal: ac.signal }), LLM.APIError);
    const ac2 = new AbortController();
    const ms = ant.messages.stream({ model: "m", max_tokens: 10, messages: [{ role: "user", content: "hi" }] }, { signal: ac2.signal });
    a.eq(ms.status, null);
    a.eq(ms.requestId, null);
    a.eq(ms.message, null);
    ac2.abort();
    await a.rejects(ms.finalText(), LLM.APIError);
    ms.close();

    const ac3 = new AbortController();
    const br = ant.messages.batches.results("batch_1", { signal: ac3.signal });
    a.eq(br.status, null);
    ac3.abort();
    await a.rejects(br.next(), LLM.APIError);
    br.close();
    ant.close();
    a.eq(ant.closed, true);

    const oai = new LLM.OpenAI({ apiKey: null, baseURL: "http://127.0.0.1:9/v1/", allowNoAuth: true, maxRetries: 0, timeout: 1000, organization: "org", project: "prj" });
    a.eq(oai.baseURL, "http://127.0.0.1:9/v1");
    a.eq(oai.maxRetries, 0);
    a.eq(oai.timeout, 1000);
    a.throws(() => new LLM.OpenAI({ bogus: 1 }), TypeError);
    a.throws(() => new LLM.OpenAI({ baseURL: "http://127.0.0.1:9/?a=1" }), TypeError);
    await a.rejects(oai.chat.completions.create({ model: "", messages: [] }), TypeError);
    await a.rejects(oai.chat.completions.create({ model: "m", messages: [], stream: true }), TypeError);
    await a.rejects(oai.chat.completions.create({ model: "m", messages: [] }, { betas: ["x"] }), TypeError);
    await a.rejects(oai.models.retrieve(""), TypeError);
    await a.rejects(oai.embeddings.create({ model: "", input: "hi" }), TypeError);
    await a.rejects(oai.models.list(undefined, { signal: ac.signal }), LLM.APIError);
    const ac4 = new AbortController();
    const cs = oai.chat.completions.stream({ model: "m", messages: [{ role: "user", content: "hi" }] }, { signal: ac4.signal });
    a.eq(cs.completion, null);
    ac4.abort();
    await a.rejects(cs.finalContent(), LLM.APIError);
    cs.close();
    await oai[Symbol.asyncDispose]();
    tr.hitN("error", 45, "Anthropic/OpenAI.validation");
});

t.test("MCPServer handleMessage and MCPClient over stdio", async (a) => {
    const srv = new LLM.MCPServer({ name: "param-mcp", version: "1.0.0", instructions: "test server" });
    srv.tool("add", {
        description: "add two numbers",
        inputSchema: { type: "object", properties: { a: { type: "number" }, b: { type: "number" } }, required: ["a", "b"] },
        handler: (args) => ({ sum: args.a + args.b })
    });
    srv.resource("mem://hello", { name: "hello", mimeType: "text/plain", read: () => "world" });
    srv.resource("mem://bin", { name: "bin", mimeType: "application/octet-stream", read: () => new Uint8Array([1, 2, 3]) });
    srv.prompt("greet", {
        description: "greeting prompt",
        arguments: [{ name: "who", required: true }],
        get: (args) => ({ messages: [{ role: "user", content: { type: "text", text: "Hello " + args.who } }] })
    });

    const initR = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: "2025-03-26", capabilities: {}, clientInfo: { name: "c", version: "1" } } })));
    a.eq(initR.result.serverInfo.name, "param-mcp");
    a.eq(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", method: "notifications/initialized" })), null);

    const rng = makeRng(1002);
    for (let i = 0; i < sanScale(60, 20); i++) {
        const x = rng.int(1000) - 500;
        const y = rng.int(1000) - 500;
        const resp = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: i + 10, method: "tools/call", params: { name: "add", arguments: { a: x, b: y } } })));
        a.ok(resp.result.content[0].text.includes(String(x + y)));
        tr.hit("random", "MCPServer.handleMessage");
    }

    const rRes = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 2, method: "resources/read", params: { uri: "mem://hello" } })));
    a.eq(rRes.result.contents[0].text, "world");
    const rBin = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 3, method: "resources/read", params: { uri: "mem://bin" } })));
    a.ok(typeof rBin.result.contents[0].blob === "string");
    const rPr = JSON.parse(await srv.handleMessage(JSON.stringify({ jsonrpc: "2.0", id: 4, method: "prompts/get", params: { name: "greet", arguments: { who: "Dyna" } } })));
    a.eq(rPr.result.messages[0].content.text, "Hello Dyna");
    const rBad = JSON.parse(await srv.handleMessage("{invalid"));
    a.ok(rBad.error && rBad.error.code === -32700);
    srv.close();
    a.eq(srv.closed, true);

    const srvScript = new F.Path(tmpDir).join("mcp_srv.js").toString();
    F.writeFile(srvScript, [
        'import { MCPServer } from "dyna:llm";',
        'const s = new MCPServer({ name: "child-mcp", version: "0.1.0" });',
        's.tool("mul", { description: "mul", inputSchema: { type: "object" }, handler: (a) => String(a.x * a.y) });',
        's.resource("mem://r1", { name: "r1", mimeType: "text/plain", read: () => "res-body" });',
        's.prompt("p1", { description: "p1", arguments: [{ name: "k" }], get: (a) => ({ messages: [{ role: "user", content: { type: "text", text: "v=" + a.k } }] }) });',
        'await s.serveStdio();'
    ].join("\n"));

    const client = new LLM.MCPClient({ command: "./dynajs", args: [srvScript] }, { name: "param-client", version: "1.0.0", timeoutMs: 5000 });
    const ci = await client.connect();
    a.eq(ci.serverInfo.name, "child-mcp");
    await client.ping();
    const tools = await client.listTools();
    a.eq(tools.length, 1);
    a.eq(tools[0].name, "mul");
    const trRes = await client.callTool("mul", { x: 6, y: 7 });
    a.eq(trRes.content[0].text, "42");
    const rList = await client.listResources();
    a.eq(rList.length, 1);
    const rRead = await client.readResource("mem://r1");
    a.eq(rRead.text, "res-body");
    const pList = await client.listPrompts();
    a.eq(pList.length, 1);
    const pGet = await client.getPrompt("p1", { k: "ok" });
    a.eq(pGet.messages[0].content.text, "v=ok");
    await client.close();
    a.eq(client.closed, true);

    a.throws(() => new LLM.MCPServer({ name: "x", version: "1", bogus: 1 }), TypeError);
    a.throws(() => new LLM.MCPClient({ url: "http://127.0.0.1:9" }, { bogus: 1 }), TypeError);
    tr.hitN("roundtrip", 30, "MCPClient.stdio");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
