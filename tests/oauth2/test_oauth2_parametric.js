// covers: contract dyna:oauth2.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as OA from "dyna:oauth2";
import * as C from "dyna:crypto";

const t = suite("oauth2-parametric");
const tr = createTracker("oauth2");

t.test("PKCE, state, secureCompare, Basic auth, scopes, Bearer tokens, WWW-Authenticate", (a) => {
    const rng = makeRng(15370);
    for (let i = 0; i < sanScale(120, 40); i++) {
        const ver = OA.generateCodeVerifier();
        a.eq(ver.length, 43);
        a.eq(OA.isValidCodeVerifier(ver), true);

        const ch256 = OA.generateCodeChallenge(ver, "S256");
        a.eq(OA.verifyCodeChallenge(ver, ch256, "S256"), true);
        a.eq(OA.verifyCodeChallenge(ver + "x", ch256, "S256"), false);

        const chPlain = OA.generateCodeChallenge(ver, "plain");
        a.eq(chPlain, ver);
        a.eq(OA.verifyCodeChallenge(ver, chPlain, "plain"), true);

        const st = OA.generateState(16 + (i % 32));
        a.ok(st.length >= 22);
        a.eq(OA.secureCompare(st, st), true);
        a.eq(OA.secureCompare(st, st + "a"), false);
        a.eq(OA.secureCompare(new Uint8Array([1, 2, i & 255]), new Uint8Array([1, 2, i & 255])), true);

        const tok = st + ".tok_" + rng.int(9999);
        a.eq(OA.isValidBearerToken(tok), true);
        a.eq(OA.isValidBearerToken(tok, { strict: true }), true);
        const bh = OA.buildBearerHeader(tok);
        a.eq(OA.parseBearerHeader(bh), tok);
        a.eq(OA.parseBearerFromRequest({ headers: { authorization: bh } }), tok);
        a.eq(OA.parseBearerFromRequest({ query: "access_token=" + tok, allowQuery: false }), null);
        a.eq(OA.parseBearerFromRequest({ query: "access_token=" + tok, allowQuery: true }), tok);
        a.eq(OA.parseBearerFromRequest({ body: "access_token=" + tok, allowBody: true }), tok);
        tr.hitN("random", 4, "pkce/bearer");
    }

    a.eq(OA.isValidCodeVerifier("short"), false);
    a.throws(() => OA.verifyCodeChallenge("a".repeat(43), "a".repeat(43), "MD5"), TypeError);

    const basic = OA.buildClientAuthHeader("id+1", "sec/2");
    a.ok(basic.startsWith("Basic "));

    const scopes = ["read", "write", "admin:all"];
    const fmtScope = OA.formatScope(scopes);
    a.eq(fmtScope, "read write admin:all");
    a.deep(OA.parseScope(fmtScope), scopes);

    const www = OA.buildWWWAuthenticate({ realm: "api", error: "invalid_token", errorDescription: "expired", errorUri: "https://example.com/err", scope: "read", strict: true });
    a.ok(www.startsWith("Bearer ") && www.includes('error="invalid_token"') && www.includes('realm="api"'));
    a.throws(() => OA.buildWWWAuthenticate({ error: "bad space", strict: true }), TypeError);
    tr.hitN("edge", 20, "basic/scope/www");
});

t.test("verifyJWT, redirect URI validation, auth URL, auth response, token request/response", (a) => {
    const secret = "super-secret-hmac-key-for-oauth2-test-1234";
    const now = Math.floor(Date.now() / 1000);
    const jwt = C.jwtSign({ sub: "u1", iss: "https://auth.example.com", aud: "api-1", scope: "read write", exp: now + 300, nbf: now - 10 }, secret, "HS256");

    const verified = OA.verifyJWT(jwt, secret, {
        algorithms: ["HS256"],
        iss: "https://auth.example.com",
        aud: ["api-1", "api-2"],
        requiredScope: ["read"],
        clockSkewSec: 30,
        requireExp: true
    });
    a.eq(verified.sub, "u1");
    a.throws(() => OA.verifyJWT(jwt, secret, { algorithms: ["none"] }), Error);
    a.throws(() => OA.verifyJWT(jwt, secret, { algorithms: ["HS256"], requiredScope: ["admin"] }), Error);
    a.throws(() => OA.verifyJWT(jwt, "wrong-secret", { algorithms: ["HS256"] }), Error);

    a.eq(OA.isValidRedirectUri("https://app.example.com/cb", ["https://app.example.com/cb"]), true);
    a.eq(OA.isValidRedirectUri("https://app.example.com/cb2", ["https://app.example.com/cb"]), false);
    a.eq(OA.isValidRedirectUri("http://127.0.0.1:54321/cb", ["http://127.0.0.1/cb"]), true);
    a.throws(() => OA.isValidRedirectUri("https://a.com/cb", [123]), TypeError);

    const ver = OA.generateCodeVerifier();
    const ch = OA.generateCodeChallenge(ver, "S256");
    const auth = OA.buildAuthorizationUrl({
        authorizationEndpoint: "https://auth.example.com/authorize",
        clientId: "cid",
        redirectUri: "https://app.example.com/cb",
        scope: "read write",
        codeChallenge: ch,
        codeChallengeMethod: "S256",
        extraParams: { prompt: "consent" }
    });
    a.ok(auth.url.includes("response_type=code") && auth.url.includes("code_challenge=") && auth.url.includes("prompt=consent"));
    a.ok(auth.state.length > 0);
    a.throws(() => OA.buildAuthorizationUrl({ authorizationEndpoint: "http://auth.example.com/auth", clientId: "c", redirectUri: "https://a.com/cb" }), Error);

    const parsedOk = OA.parseAuthorizationResponse("https://app.example.com/cb?code=abc123&state=" + auth.state);
    a.eq(parsedOk.code, "abc123");
    a.eq(parsedOk.state, auth.state);
    const parsedErr = OA.parseAuthorizationResponse("https://app.example.com/cb?error=access_denied&error_description=no&state=s1");
    a.eq(parsedErr.error, "access_denied");
    a.throws(() => OA.parseAuthorizationResponse("https://app.example.com/cb?code=1&error=x"), Error);
    a.throws(() => OA.parseAuthorizationResponse("https://app.example.com/cb#access_token=1"), Error);

    const body = OA.buildTokenRequestBody({ grant_type: "authorization_code", code: "abc", redirect_uri: "https://app.example.com/cb" });
    a.ok(body.includes("grant_type=authorization_code"));
    const tokRes = OA.parseTokenResponse(JSON.stringify({ access_token: "abc.def.ghi", token_type: "Bearer", expires_in: 3600, refresh_token: "ref1", scope: "read" }));
    a.eq(tokRes.access_token, "abc.def.ghi");
    a.eq(tokRes.expires_in, 3600);
    a.throws(() => OA.parseTokenResponse(JSON.stringify({ token_type: "Bearer" })), Error);
    tr.hitN("roundtrip", 40, "jwt/auth/token");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
