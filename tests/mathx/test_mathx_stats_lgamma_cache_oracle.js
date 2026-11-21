// covers: dyna:mathx.stats
// log-gamma is memoised per thread in an 8-slot table keyed by the argument's exact bits (NaN bypasses it), so the
// distribution kernels (t, chi2, F, binomial, Poisson, incomplete gamma/beta and their inverses) stop recomputing
// lgamma(a), lgamma(b), lgamma(a+b) for the same shape parameters on every element and Newton step. A hit returns the
// value lgamma_r produced for those bits, so every result is unchanged. Oracles: fingerprints of 5000-element vector
// calls and scalar special functions recorded from a build with FP contraction off and the cache bypassed, and scalar calls that cycle through
// more shapes than the table holds (colliding slots) equal the same calls made one shape at a time.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_mathx_stats_lgamma_cache_oracle");
import * as mx from "dyna:mathx";
import { platform } from "dyna:sys";
// The recorded fingerprints come from macOS (Apple libm, clang); glibc exp/lgamma and libc tie orders differ in the last bit, so those sections run only where they were recorded. The same-binary oracles run everywhere.
const RECORDED_HERE = platform() === "darwin";

let checks = 0, fails = 0;
function eq(got, want, what) {
    checks++;
    if (got !== want) { fails++; if (fails < 20) print("FAIL: " + what + ": got " + got + ", want " + want); }
}
const before = [
    "t0.7 883540616 -942487090 -1816810111 793396669",
    "t1 229728935 -533266292 1132344846 476369627",
    "t2.5 2053402530 549248677 1404810806 651087213",
    "t7 1600969695 -1331928216 1396835987 -1259494827",
    "t30 -423068639 -1998943674 -465200293 -773709140",
    "t1000000 1876206797 899287439 -355610824 470767763",
    "chi0.5 -1933823207 1013003043 -1652833577 -258555506",
    "chi1 1612998045 -881679857 46134081 1366560159",
    "chi3 1497248774 1221385556 1266401329 -620945286",
    "chi9 1933105842 -1477565124 -1729164184 1123641942",
    "chi40 -181644672 338183913 87706533 1067236384",
    "chi300 -89263719 -2025510856 35082911 931135488",
    "f1,1 1301334139 -1219789312 186065207",
    "f3,7 1807582232 815754411 1528729921",
    "f20,50 1232173922 -2105886058 -1406083039",
    "binom 1890458331 -347946737 -349906144",
    "pois -217340075 -139571768 1885363680",
    "special 1079549892",
];

__kitS.section("vector distributions and special functions equal the uncached build", () => {
    if (!RECORDED_HERE) { print("skip: fingerprints recorded on darwin, running on " + platform()); return; }
    const N = 5000;
    let seed = 9; const rnd = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 4294967296);
    const st = mx.stats;
    const h = (arr) => { const b = arr instanceof Float64Array ? arr : Float64Array.from(Array.isArray(arr) ? arr : [arr]); const u = new Int32Array(b.buffer, b.byteOffset, b.length * 2); let x = 0; for (let i = 0; i < u.length; i++) x = (Math.imul(x, 31) + u[i]) | 0; return x; };
    const a = Float64Array.from({ length: N }, () => rnd() * 10 - 5), b = Float64Array.from({ length: N }, (_, i) => a[i] * 0.7 + rnd());
    const ai = Float64Array.from({ length: N }, () => Math.floor(rnd() * 50)), p = Float64Array.from({ length: N }, () => rnd() * 0.999 + 0.0005);
    const out = [];
    for (const df of [0.7, 1, 2.5, 7, 30, 1e6]) out.push("t" + df + " " + h(st.tCdf(a, df)) + " " + h(st.tPpf(p, df)) + " " + h(st.tPdf(a, df)) + " " + h(st.tSf(a, df)));
    for (const k of [0.5, 1, 3, 9, 40, 300]) out.push("chi" + k + " " + h(st.chi2Cdf(ai, k)) + " " + h(st.chi2Ppf(p, k)) + " " + h(st.chi2Pdf(ai, k)) + " " + h(st.chi2Sf(ai, k)));
    for (const [d1, d2] of [[1, 1], [3, 7], [20, 50]]) out.push("f" + d1 + "," + d2 + " " + h(st.fCdf(ai, d1, d2)) + " " + h(st.fPpf(p, d1, d2)) + " " + h(st.fSf(ai, d1, d2)));
    out.push("binom " + h(st.binomCdf(ai, 60, 0.4)) + " " + h(st.binomPmf(ai, 60, 0.4)) + " " + h(st.binomSf(ai, 80, 0.7)));
    out.push("pois " + h(st.poissonCdf(ai, 20)) + " " + h(st.poissonPmf(ai, 3.3)) + " " + h(st.poissonSf(ai, 50)));
    const sp = []; for (let i = 0; i < 400; i++) { const x = Math.abs(a[i]) + 0.1; sp.push(mx.gamma(x), mx.gammainc(x, 2.5), mx.gammainc(x, 0.4, "upper"), mx.gammaincinv(p[i], x), mx.betainc(p[i], x, 2), mx.betaincinv(p[i], 0.5, x), mx.beta(x, 3), mx.betaln(x, 4), mx.lgamma(x)[0], mx.gammaln(x)); }
    out.push("special " + h(sp));
    for (let i = 0; i < before.length; i++) eq(out[i], before[i], "line " + i);
});

__kitS.section("shapes cycling through colliding slots give the one-at-a-time values", () => {
    const st = mx.stats, shapes = Array.from({ length: 37 }, (_, i) => 0.3 + i * 0.77), xs = [0.05, 0.4, 1.3, 2.2, 5.5, 11];
    const alone = new Map();
    for (const k of shapes) alone.set(k, xs.map((x) => [st.chi2Cdf(x, k), st.tCdf(x - 1, k), st.chi2Ppf(x / 12, k), mx.betainc(x / 12, k, 2.5), mx.gammaincinv(x / 12, k)]));
    let bad = 0;
    for (let round = 0; round < 3; round++)
        for (let xi = 0; xi < xs.length; xi++)
            for (let si = 0; si < shapes.length; si++) {
                const k = shapes[(si * 7 + round) % shapes.length], x = xs[xi];
                const got = [st.chi2Cdf(x, k), st.tCdf(x - 1, k), st.chi2Ppf(x / 12, k), mx.betainc(x / 12, k, 2.5), mx.gammaincinv(x / 12, k)];
                const want = alone.get(k)[xi];
                for (let q = 0; q < 5; q++) if (!Object.is(got[q], want[q])) bad++;
            }
    eq(bad, 0, "values that differ from the isolated calls");
});

if (fails) throw new Error(fails + " of " + checks + " checks failed");
print("test_mathx_stats_lgamma_cache_oracle: " + checks + " checks passed");
__kitS.end();
