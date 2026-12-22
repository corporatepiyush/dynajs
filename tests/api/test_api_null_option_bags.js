// covers: contract dyna:validate.* dyna:config.* dyna:oauth2.* dyna:vec.* dyna:http.* dyna:net.* dyna:nn.* dyna:llm.* dyna:ml.*
// An optional options bag is left out or undefined: null is a TypeError, never read as absent.
import { isJWT } from "dyna:validate";
import { TOML } from "dyna:config";
import * as oauth2 from "dyna:oauth2";
import { VectorIndex } from "dyna:vec";
import { HTTPClient } from "dyna:http";
import * as net from "dyna:net";
import * as nn from "dyna:nn";
import { Anthropic, OpenAI } from "dyna:llm";
import * as ml from "dyna:ml";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("test_api_null_option_bags");
const dir = (sys.getEnv("TMPDIR") || ".") + "/null-bags-" + sys.pid();
const index = () => { const v = new VectorIndex({ dims: 2 }); v.add(new Uint32Array([1]), new Float32Array([1, 0])); return v; };
const one = () => nn.Tensor.from([1], [1, 1], "f32");
const JWT = "eyJhbGciOiJIUzI1NiJ9.eyJhIjoxfQ.c2ln";
const key = { apiKey: "k", baseURL: "http://127.0.0.1:1", maxRetries: 0 };

const rows = [
    ["IsJWT", (o) => isJWT(JWT, o)],
    ["TOML.parse", (o) => TOML.parse("a = 1", o)],
    ["isValidBearerToken", (o) => oauth2.isValidBearerToken("abc", o)],
    ["VectorIndex.search", (o) => index().search(new Float32Array([1, 0]), 1, o)],
    ["VectorIndex.save", (o) => index().save(new file.Path(dir + "/s.vec"), o)],
    ["VectorIndex.saveOffload", (o) => index().saveOffload(new file.Path(dir + "/o.vec"), o)],
    ["VectorIndex.load", async (o) => { await index().save(new file.Path(dir + "/l.vec")); return VectorIndex.load(new file.Path(dir + "/l.vec"), o); }],
    ["HTTPClient", (o) => new HTTPClient(1024, o)],
    ["LengthFieldDecoder options", (o) => net.lengthFieldDecoder(o)],
    ["LengthFieldDecoder dyna", (o) => net.lengthFieldDecoder({ dyna: o })],
    ["DelimiterDecoder dyna", (o) => net.delimiterDecoder({ delimiter: "\n", dyna: o })],
    ["matmul", (o) => nn.matmul(one(), one(), o)],
    ["Anthropic request options", async (o) => { const c = new Anthropic(key); try { await c.messages.create({ model: "m", max_tokens: 1, messages: [] }, o); } catch (e) { if (e instanceof TypeError) throw e; } finally { c.close(); } }],
    ["trainTestSplit", (o) => ml.trainTestSplit(4, o)],
    ["kFold", (o) => ml.kFold(10, o)],
    ["stratifiedKFold", (o) => ml.stratifiedKFold([0, 0, 0, 0, 0, 1, 1, 1, 1, 1], o)],
];

const settle = async (fn) => { try { await fn(); return null; } catch (e) { return e; } };

t.test("a required bag that is null is a TypeError", async (a) => {
    a.throws(() => new Anthropic(null), TypeError, "Anthropic");
    a.throws(() => new OpenAI(null), TypeError, "OpenAI");
    const c = new Anthropic(key);
    a.ok((await c.files.upload(null).catch((e) => e)) instanceof TypeError, "files.upload");
    c.close();
});

t.test("undefined is the absent bag and null is a TypeError", async (a) => {
    file.makeDir(new file.Path(dir), { recursive: true });
    for (const [id, fn] of rows) {
        const ok = await settle(() => fn(undefined));
        a.ok(ok === null, id + ": undefined is accepted (got " + ok + ")");
        const bad = await settle(() => fn(null));
        a.ok(bad instanceof TypeError, id + ": null is refused (got " + bad + ")");
    }
});

await t.run();
sys.exec("rm", ["-rf", dir]);
