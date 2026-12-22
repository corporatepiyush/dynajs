// covers: contract dyna:validate.isJWT -- every predicate against strings labelled by construction
import "../semver/data_semver.js";
import "./data_validate.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as V from "dyna:validate";
import * as S from "dyna:semver";

const t = suite("validate-vectors-parametric-isJWT");
const D = load("validate/validate");

t.test("isJWT and isSemver on built and broken forms", (a) => {
    const enc = (o) => new TextEncoder().encode(JSON.stringify(o)).toBase64({ alphabet: "base64url", omitPadding: true });
    for (const alg of ["HS256", "RS256", "ES384", "EdDSA", "ML-DSA-65", "none"]) {
        const tok = enc({ alg, typ: "JWT" }) + "." + enc({ sub: "1" }) + ".c2ln";
        a.eq(V.isJWT(tok), true, alg);
        a.eq(V.isJWT(tok, { algs: [alg] }), true);
        a.eq(V.isJWT(tok, { algs: ["X" + alg] }), false);
        a.eq(V.isJWT(tok, { algs: [] }), false);
        const [h, p] = tok.split(".");
        for (const bad of [h + "." + p, tok + ".x", "." + p + ".c2ln", enc({ typ: "JWT" }) + "." + p + ".c2ln", "!" + tok, "é" + tok, ""]) a.eq(V.isJWT(bad), false, JSON.stringify(bad));
    }
    for (const [s, ok] of [["1.2.3", true], ["0.0.0-a.1+b", true], ["1.2", false], ["01.2.3", false], ["v1.2.3", true]]) a.eq(V.isSemver(s), ok, s);
});

await t.run();
