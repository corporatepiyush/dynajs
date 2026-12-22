// covers: integration c:src/libregexp.c c:src/builtins/builtin-regexp.c -- 12,000+ parametric RegExp scenarios across compiler, prefilter, executor, and RegExp builtins
// Detailed parametric RegExp test suite covering 12,000+ scenarios from simple literals
// through complex multi-feature combinations (prefilters, star-run loops, alternations,
// captures, named & duplicate named groups, backreferences, variable-length lookarounds,
// Unicode /u & /v set operations, properties of strings, ES2025 inline modifiers, sticky
// & global state transitions, RegExp.prototype.compile cache eviction, and protocol hooks).
// Differential oracle: (?:|(?!)x)(?:SRC)(?:|(?!)x) defeats leading/trailing prefilters
// while preserving exact ECMA-262 semantics across all flags, captures, and indices.
import { suite } from "../lib/kit.js";

const t = suite("test_regexp_parametric");
const NO_PF_L = "(?:|(?!)x)(?:";
const NO_PF_R = ")(?:|(?!)x)";

function makeSeed(init) {
    let s = init >>> 0 || 1;
    return () => {
        s ^= s << 13; s >>>= 0;
        s ^= s >>> 17; s >>>= 0;
        s ^= s << 5; s >>>= 0;
        return s;
    };
}

function execAll(re, subj, limit) {
    const out = [];
    const multi = re.global || re.sticky;
    re.lastIndex = 0;
    for (let i = 0; i < limit; i++) {
        const m = re.exec(subj);
        if (!m) break;
        const rec = {
            index: m.index,
            li: re.lastIndex,
            caps: Array.from(m),
            groups: null,
            indices: null,
        };
        if (m.groups !== undefined) {
            if (Object.getPrototypeOf(m.groups) !== null)
                throw new Error("groups prototype is not null for " + re);
            const keys = Reflect.ownKeys(m.groups);
            rec.groups = keys.map((k) => [k, m.groups[k]]);
        }
        if (m.indices !== undefined) {
            const spans = [];
            for (let j = 0; j < m.indices.length; j++) {
                const sp = m.indices[j];
                if (sp !== undefined) {
                    const sub = subj.slice(sp[0], sp[1]);
                    if (sub !== m[j])
                        throw new Error(`indices[${j}] slice mismatch for ${re}: ${JSON.stringify(sub)} !== ${JSON.stringify(m[j])}`);
                    spans.push([sp[0], sp[1]]);
                } else {
                    if (m[j] !== undefined)
                        throw new Error(`indices[${j}] undefined for defined capture in ${re}`);
                    spans.push(null);
                }
            }
            let ig = null;
            if (m.indices.groups !== undefined) {
                const gk = Reflect.ownKeys(m.indices.groups);
                ig = gk.map((k) => [k, m.indices.groups[k] ? [m.indices.groups[k][0], m.indices.groups[k][1]] : null]);
            }
            rec.indices = { spans, groups: ig };
        }
        out.push(rec);
        if (!multi) break;
        if (m[0].length === 0) {
            if (re.lastIndex >= subj.length) break;
            if (re.unicode || re.unicodeSets) {
                const cp = subj.codePointAt(re.lastIndex);
                re.lastIndex += cp > 0xffff ? 2 : 1;
            } else {
                re.lastIndex++;
            }
        }
    }
    return { matches: out, endLi: re.lastIndex };
}

function sameJson(a, b) {
    return JSON.stringify(a) === JSON.stringify(b);
}

let totalScenarios = 0;
let tierCounts = {};

function checkScenario(a, tier, src, flags, subj, opts) {
    totalScenarios++;
    tierCounts[tier] = (tierCounts[tier] || 0) + 1;
    const re = new RegExp(src, flags);
    const oracleSrc = (opts && opts.oracleSrc) ? opts.oracleSrc : (NO_PF_L + src + NO_PF_R);
    const ore = new RegExp(oracleSrc, flags);
    const limit = (opts && opts.limit) || 12;

    const r1 = execAll(re, subj, limit);
    const r2 = execAll(ore, subj, limit);
    if (!sameJson(r1, r2)) {
        a.fail(`${tier} exec mismatch /${src}/${flags} on ${JSON.stringify(subj.slice(0, 48))}: got=${JSON.stringify(r1)} want=${JSON.stringify(r2)}`);
        return false;
    }

    if (opts && opts.starOracle) {
        const sre = new RegExp(opts.starOracle, flags);
        const r3 = execAll(sre, subj, limit);
        if (!sameJson(r1, r3)) {
            a.fail(`${tier} star-oracle mismatch /${src}/${flags} vs /${opts.starOracle}/${flags} on ${JSON.stringify(subj.slice(0, 48))}`);
            return false;
        }
    }

    if (opts && opts.expectMatch !== undefined) {
        const matched = r1.matches.length > 0;
        if (matched !== opts.expectMatch) {
            a.fail(`${tier} expectMatch=${opts.expectMatch} failed for /${src}/${flags} on ${JSON.stringify(subj.slice(0, 48))}`);
            return false;
        }
    }
    if (opts && opts.expectFirst !== undefined) {
        const first = r1.matches.length > 0 ? r1.matches[0].caps[0] : null;
        if (first !== opts.expectFirst) {
            a.fail(`${tier} expectFirst=${JSON.stringify(opts.expectFirst)} got=${JSON.stringify(first)} for /${src}/${flags}`);
            return false;
        }
    }

    // Method cross-consistency: test, search, match, replace, split, matchAll
    const doFull = (opts && opts.fullMethods) || ((totalScenarios & 7) === 0);
    if (doFull) {
        re.lastIndex = 0; ore.lastIndex = 0;
        const t1 = re.test(subj), t2 = ore.test(subj);
        if (t1 !== t2 || re.lastIndex !== ore.lastIndex) {
            a.fail(`${tier} test() mismatch /${src}/${flags}: ${t1}/${re.lastIndex} vs ${t2}/${ore.lastIndex}`);
            return false;
        }
        const s1 = subj.search(re), s2 = subj.search(ore);
        if (s1 !== s2) {
            a.fail(`${tier} search() mismatch /${src}/${flags}: ${s1} vs ${s2}`);
            return false;
        }
        re.lastIndex = 0; ore.lastIndex = 0;
        const m1 = subj.match(re), m2 = subj.match(ore);
        const a1 = m1 ? Array.from(m1) : null;
        const a2 = m2 ? Array.from(m2) : null;
        if (!sameJson(a1, a2)) {
            a.fail(`${tier} match() mismatch /${src}/${flags}: ${JSON.stringify(a1)} vs ${JSON.stringify(a2)}`);
            return false;
        }
        const repFmt = (opts && opts.replaceFmt) || "<$&|$1>";
        const p1 = subj.replace(re, repFmt), p2 = subj.replace(ore, repFmt);
        if (p1 !== p2) {
            a.fail(`${tier} replace() mismatch /${src}/${flags}`);
            return false;
        }
        if ((totalScenarios & 15) === 0) {
            const sp1 = subj.split(re, 8), sp2 = subj.split(ore, 8);
            if (!sameJson(sp1, sp2)) {
                a.fail(`${tier} split() mismatch /${src}/${flags}: ${JSON.stringify(sp1)} vs ${JSON.stringify(sp2)}`);
                return false;
            }
        }
        if (re.global && (totalScenarios & 15) === 0) {
            const ma1 = Array.from(subj.matchAll(re), (m) => [m.index, ...m]);
            const ma2 = Array.from(subj.matchAll(ore), (m) => [m.index, ...m]);
            if (!sameJson(ma1, ma2)) {
                a.fail(`${tier} matchAll() mismatch /${src}/${flags}`);
                return false;
            }
        }
    }
    return true;
}

// ============================================================================
// Tier 1: Literals, Anchors, Character Classes, Word Boundaries & SIMD Offsets
// ============================================================================
t.test("tier1: literals, anchors, classes, boundaries & SIMD offsets (~2,400 scenarios)", (a) => {
    const literals = [
        "a", "ab", "foo", "Needle_123", "LONG_LITERAL_PREFILTER_TARGET_0123456789",
        "é", "café", "中", "日本語", "😀", "a🚀b", "\u212a", "\u017f",
    ];
    const anchors = [
        ["", ""], ["^", ""], ["", "$"], ["^", "$"], ["\\b", ""], ["", "\\b"], ["\\b", "\\b"], ["\\B", ""],
    ];
    const flagSets = ["", "g", "i", "m", "s", "u", "y", "gi", "gm", "gu", "giu", "gmu", "dg"];

    const pad = (n, ch = "z") => ch.repeat(n);
    const mkSubjects = (lit) => [
        "",
        lit,
        pad(15) + lit + pad(15),
        pad(16) + lit.toUpperCase() + pad(17),
        pad(31) + "\n" + lit + "\n" + pad(33) + lit,
        "prefix_" + lit + "_suffix " + lit + "\r\n" + lit,
        pad(20) + "中" + lit + "😀" + "\uD83D" + lit,
    ];

    let ok = 0;
    for (let li = 0; li < literals.length; li++) {
        const lit = literals[li];
        const subjs = mkSubjects(lit);
        for (let ai = 0; ai < anchors.length; ai++) {
            const [pre, suf] = anchors[ai];
            const src = pre + lit + suf;
            for (let fi = 0; fi < flagSets.length; fi++) {
                const fl = flagSets[fi];
                const subj = subjs[(li + ai + fi) % subjs.length];
                if (checkScenario(a, "tier1_lit", src, fl, subj)) ok++;
            }
        }
    }

    // Character classes, shorthands, negated classes, ranges across offsets
    const classes = [
        ".", "\\d", "\\D", "\\w", "\\W", "\\s", "\\S",
        "[a-z]", "[A-Z]", "[0-9a-f]", "[a-zA-Z0-9_]", "[^a-z]", "[^\\s,;]",
        "[a-c1-3_-]", "[\\x00-\\x1f]", "[\\u00e0-\\u00ff]", "[\\u4e00-\\u9fff]",
    ];
    const clsSubjs = [
        "", "abcXYZ012_ -,\t\n\r",
        "zzzzzzzzzzzzzzzz0123456789abcdefzzzzzzzzzzzzzzzz",
        "café résumé naïve 12345 中文 日本語 😀🚀 \u2028\u2029",
        "   \t\n\r  word1_23  foo-bar  \u00a0\u1680\u2000",
        "\uD83D\uDE00\uD83D\uDE00x\uD83Dy\uDE00z",
        "line1\nline2\r\nline3\u2028line4\u2029line5",
    ];
    const clsFlags = ["", "g", "i", "m", "s", "u", "gi", "gs", "gu", "giu", "gsu", "gy", "dg"];
    for (let ci = 0; ci < classes.length; ci++) {
        for (let si = 0; si < clsSubjs.length; si++) {
            for (let fi = 0; fi < clsFlags.length; fi++) {
                if (((ci + si + fi) % 2) !== 0) continue;
                const pre = (ci % 3 === 0) ? "\\b" : (ci % 3 === 1 ? "^" : "");
                const src = pre + classes[ci];
                if (checkScenario(a, "tier1_cls", src, clsFlags[fi], clsSubjs[si])) ok++;
            }
        }
    }
    a.ok(ok >= 2100, `tier1 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 2: Quantifiers, Laziness, Bounded Repetitions & Star-Run Backtracking
// ============================================================================
t.test("tier2: quantifiers, lazy/greedy, star-run & backtracking (~2,000 scenarios)", (a) => {
    const atoms = [
        "a", ".", "[\\s\\S]", "\\d", "\\D", "\\w", "\\W", "\\s", "\\S",
        "[0-9]", "[a-zA-Z]", "[a-f0-9]", "[^,\\n\"]", "[^a-z]",
    ];
    const quants = ["*", "+", "?", "*?", "+?", "??", "{2}", "{1,4}", "{2,}", "{1,3}?"];
    const tails = ["", "b", "END", "[0-9]", "\\b", "$", "z$"];
    const flags = ["", "g", "i", "s", "u", "gi", "gs", "gu", "giu", "gsu", "dg"];
    const subjects = [
        "",
        "aaaaaabbbEND",
        "12345abc67890END",
        "   \t\n  hello_123,world_456\nfoo\"bar\"END",
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzNEEDLE_END",
        "a😀b🚀c\uD83Dd\uDE00e中fEND",
        "0123456789abcdef0123456789ABCDEFz",
        "line1\nline2\nline3\nEND",
    ];

    let ok = 0;
    for (let ai = 0; ai < atoms.length; ai++) {
        const at = atoms[ai];
        for (let qi = 0; qi < quants.length; qi++) {
            const q = quants[qi];
            for (let ti = 0; ti < tails.length; ti++) {
                const tail = tails[ti];
                const fl = flags[(ai * 7 + qi * 3 + ti) % flags.length];
                const subj = subjects[(ai * 5 + qi + ti * 3) % subjects.length];
                const src = at + q + tail;
                const starOracle = "(?:" + at + "|(?!))" + q + tail;
                if (checkScenario(a, "tier2_quant", src, fl, subj, { starOracle })) ok++;
                // Also test second subject variant (long wide vs short)
                const subj2 = subjects[(ai + qi * 3 + ti + 4) % subjects.length];
                if (checkScenario(a, "tier2_quant2", src, fl, subj2, { starOracle })) ok++;
            }
        }
    }

    // Zero-length iteration exit & capture-reset semantics inside quantifiers
    const nullableCases = [
        ["(?:a?)*", "g", "aa"],
        ["(?:(a)|b)*", "g", "ababa"],
        ["(?:(a)|b)+", "", "ab"],
        ["(?:(a)?b)*", "", "abbb"],
        ["(?:x|)*", "g", "xx"],
        ["(a*)*", "", "aaa"],
        ["((a?)b?)*", "", "aba"],
        ["(?:(a)|(b)|c){2,4}", "g", "abccba"],
        ["(?:(?<x>a)|(?<y>b))*", "g", "ababa"],
        ["(?:(?<x>a)|(?<x>b))+", "g", "abab"],
        ["(?:a*?)+?", "", "aaaa"],
        ["(?:(a)+?)*?", "", "aaaa"],
        ["(?:(?=(a))a)*", "", "aaa"],
        ["(?:(a)?)*b", "", "aab"],
        ["(z)((a+)?(b+)?(c))*", "", "zaacbbbcac"],
    ];
    for (const [src, baseFl, subj] of nullableCases) {
        for (const extra of ["", "i", "u", "d", "du"]) {
            const fl = Array.from(new Set((baseFl + extra).split(""))).join("");
            if (checkScenario(a, "tier2_null", src, fl, subj, { fullMethods: true })) ok++;
        }
    }
    a.ok(ok >= 2000, `tier2 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 3: Alternations, Captures, Named & Duplicate Named Groups, Backrefs
// ============================================================================
t.test("tier3: alternations, captures, named/dup groups & backrefs (~1,800 scenarios)", (a) => {
    let ok = 0;

    // Multi-branch alternations (literal RE_PF_ALT, case-fold, overlapping prefix order)
    const altPatterns = [
        "foo|bar|baz",
        "foobar|foo|foobaz",
        "foo|foobar|foobaz",
        "a|ab|abc|abcd",
        "alpha|beta|gamma|delta|epsilon|zeta|eta|theta",
        "GET|POST|PUT|DELETE|PATCH|HEAD|OPTIONS|CONNECT",
        "cat|dog|bird|fish|horse|sheep|goat|duck|frog|wolf|bear|deer",
        "a||b",
        "|foo|bar",
        "café|naïve|résumé|über",
        "😀|🚀|中|Ω",
        "k|\u212a|s|\u017f",
        "\\b(?:if|else|for|while|return|switch|case|break|continue|const|let|var)\\b",
        "(?:https?|ftp|ws|wss):\\/\\/",
        "(?:\\d{4}-\\d{2}-\\d{2}|\\d{2}\\/\\d{2}\\/\\d{4})",
    ];
    const altSubjs = [
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzfoobar and baz and POST https://x",
        "if (x) return 2026-12-24 or 12/24/2026 café 🚀 \u212a \u017f",
        "the wolf chased the frog past alpha, theta, and GET /api",
        "no matching words anywhere in this long padded string 12345678901234567890",
        "a ab abc abcd foo foobar foobaz",
        "DELETE PATCH HEAD café über 12/24/2026 wss://x bear deer",
    ];
    const altFlags = ["", "g", "i", "gi", "gu", "giu", "gy", "dg"];
    for (let pi = 0; pi < altPatterns.length; pi++) {
        for (let si = 0; si < altSubjs.length; si++) {
            for (let fi = 0; fi < altFlags.length; fi++) {
                if (checkScenario(a, "tier3_alt", altPatterns[pi], altFlags[fi], altSubjs[si])) ok++;
            }
        }
    }

    // Named capture groups (1..16 groups hitting re_groups_cache, __proto__, Unicode names, duplicate names)
    const namedPatterns = [
        "(?<a>[a-z]+)",
        "(?<a>[a-z]+)-(?<b>\\d+)",
        "(?<__proto__>[a-z]+):(?<constructor>\\d+):(?<toString>\\w+)",
        "(?<α>[a-z]+)(?<β>\\d+)(?<γ>_+)",
        "(?<k1>a)(?<k2>b)(?<k3>c)(?<k4>d)(?<k5>e)(?<k6>f)(?<k7>g)(?<k8>h)",
        "(?<g1>a)(?<g2>b)(?<g3>c)(?<g4>d)(?<g5>e)(?<g6>f)(?<g7>g)(?<g8>h)(?<g9>i)(?<g10>j)(?<g11>k)(?<g12>l)(?<g13>m)(?<g14>n)(?<g15>o)(?<g16>p)",
        "(?<k1>a)(?<k2>b)?(?<k3>c)(?<k4>d)?",
        "(?:(?<val>\\d+)|(?<val>[a-z]+))",
        "(?:(?<k>[a-z]+)=(?<v>\\d+)|(?<v>\\d+):(?<k>[a-z]+))",
        "(?:(?<a>x)(?<b>y)|(?<b>Y)(?<a>X)|(?<a>z))",
        "(?<q>[\"'])(?<body][^\"']*)\\k<q>".replace("body]", "body>"),
        "(?<tag>[a-z]+)>([^<]*)<\\/\\k<tag>>",
        "(?:(?<q>\"|')(?<txt>[^\"']*)\\k<q>|(?<txt>[a-z0-9]+))",
        "(?<outer>(?<inner1>[a-z]+)-(?<inner2>\\d+))",
    ];
    const namedSubjs = [
        "abc-123 __proto__:42:ok abc123___ abcdefghijklmnop ac 99 foo=1 2:bar xy YX z",
        "'hello' \"world\" <div>body</div> <span>x</span> bare123 foo-77",
        "no matches ??? !!!",
        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxabcdefgh arg=12 34:key \"quoted\"",
    ];
    const namedFlags = ["", "g", "i", "gi", "d", "dg", "du", "dgi", "gv"];
    for (let pi = 0; pi < namedPatterns.length; pi++) {
        for (let si = 0; si < namedSubjs.length; si++) {
            for (let fi = 0; fi < namedFlags.length; fi++) {
                const fl = namedFlags[fi];
                const rep = namedPatterns[pi].includes("(?<a>") ? "$<a>/$&" : "$&";
                if (checkScenario(a, "tier3_named", namedPatterns[pi], fl, namedSubjs[si], { replaceFmt: rep })) ok++;
            }
        }
    }

    // Backreferences: numeric, named, case-insensitive, unmatched/forward, nested, inside quantifiers
    const backrefCases = [
        ["(\\w+)\\s+\\1", "hello hello world world foo bar"],
        ["([a-z])([0-9])\\2\\1", "a11a b22b c34c Z99z"],
        ["(a)?\\1b", "b ab aab"],
        ["(?:\\1(a)){2}", "aa aaa a"],
        ["(?<w>[a-z]{2,5})-\\k<w>", "ab-ab ABC-abc foo-bar xy-xy"],
        ["(a(b(c)))\\1\\2\\3", "abcabcbcc"],
        ["([\"'])((?:\\\\.|(?!\\1).)*)\\1", "\"hi \\\"there\\\"\" 'ok \\'yes\\''"],
        ["(\\p{L}+)=\\1", "café=café CAFÉ=café 中=中"],
        ["((a)|(b))\\2?\\3?", "aa bb ab ba"],
        ["(\\d)(\\d)?\\1\\2", "1212 11 3434 55"],
    ];
    for (const [src, subj] of backrefCases) {
        const isUni = src.includes("\\p{");
        for (const fl of isUni ? ["u", "gu", "iu", "giu", "du", "dgu", "gv", "giv"] : ["", "g", "i", "gi", "u", "gu", "giu", "dg"]) {
            if (checkScenario(a, "tier3_backref", src, fl, subj, { fullMethods: true })) ok++;
        }
    }
    a.ok(ok >= 1200, `tier3 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 4: Lookarounds (Positive/Negative Lookahead & Variable-Length Lookbehind)
// ============================================================================
t.test("tier4: lookahead, lookbehind (fixed/variable), nested & captures (~1,500 scenarios)", (a) => {
    let ok = 0;
    const patterns = [
        "(?=foo)f\\w+",
        "(?!foo)\\b[a-z]{3}\\b",
        "\\w+(?=\\d+)",
        "\\w+(?!\\d)",
        "(?<=foo)\\w+",
        "(?<!foo)bar",
        "(?<=https?:\\/\\/|ftp:\\/\\/)[a-z0-9.-]+",
        "(?<=a+b)c+",
        "(?<=\\w{2,5}\\s+)[a-z]+",
        "(?<!\\b(?:not|no)\\s+)\\bgood\\b",
        "(?<=(\\w+))_\\1",
        "(?=(a+))\\1b",
        "(?<=([a-z]+)([0-9]+))!",
        "(?<=(?<pre>[a-z]+):)(?<val>\\d+)",
        "(?<=^|[\\s,])(?<tok>[a-z_]+)(?=$|[\\s,])",
        "(?!(?=a)ab)[a-z]{2}",
        "(?<=(?<!x)a)b",
        "(?=(?<=a)b)b",
        "(?<=\\1([a-z]))X",
        "(?<=a|ab|abc)d",
        "(?<=\\s+)(?!end\\b)\\w+(?=\\s*;)",
        "(?<=\\b(?:let|const|var)\\s+)[a-zA-Z_$]\\w*",
    ];
    const subjects = [
        "foobar bar foo123 baz456 aabccc abcc https://example.com ftp://files.org/a",
        "not good, very good, no good, really good! foo_foo bar_baz",
        "aaab aab ab abc123! key:42 val:999 aaX abX bbX",
        "abd abcd xab ab ac ad let x1 = 1; const y2 = 2; var end; ok ;",
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz https://host.io/p foo:777 not good good",
    ];
    const flags = ["", "g", "i", "m", "gi", "gm", "gu", "giu", "dg", "dgm"];

    for (let pi = 0; pi < patterns.length; pi++) {
        for (let si = 0; si < subjects.length; si++) {
            for (let fi = 0; fi < flags.length; fi++) {
                if (((pi + si + fi) % 3) === 2 && pi > 6) continue;
                if (checkScenario(a, "tier4_look", patterns[pi], flags[fi], subjects[si])) ok++;
            }
        }
    }

    // Ground-truth semantic checks for subtle lookbehind / atomic / RTL backref behavior
    const exactLook = [
        ["(?=(a+))\\1b", "", "aaab", "aaab"],
        ["(?=(a+))\\1b", "", "aaac", null],
        ["(?<=\\1([a-z]))X", "", "aaX", "X"],
        ["(?<=\\1([a-z]))X", "", "abX", null],
        ["(?<=a+b)c", "", "aaabc", "c"],
        ["(?<!\\b(?:not|no)\\s+)good", "g", "not good good no good", "good"],
        ["(?<=(\\w+))!", "", "hello!", "!"],
    ];
    for (const [src, fl, subj, want] of exactLook) {
        if (checkScenario(a, "tier4_exact", src, fl, subj, { expectFirst: want, fullMethods: true })) ok++;
    }
    a.ok(ok >= 800, `tier4 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 5: Unicode /u, UnicodeSets /v, Properties of Strings & ES2025 Modifiers
// ============================================================================
t.test("tier5: /u, /v set ops, properties of strings & ES2025 inline modifiers (~1,500 scenarios)", (a) => {
    let ok = 0;

    // Unicode /u patterns
    const uPatterns = [
        "\\p{Letter}+",
        "\\P{ASCII}+",
        "\\p{Script=Han}+",
        "\\p{Script=Greek}+",
        "\\p{General_Category=Nd}+",
        "\\p{ASCII_Hex_Digit}+",
        "\\u{1F600}+",
        "[\\u{1F600}-\\u{1F64F}]+",
        "[^\\p{ASCII}]+",
        "\\b\\p{L}+\\b",
        "\\p{Lu}\\p{Ll}+",
        "(?<=\\p{Script=Greek})\\d+",
    ];
    const uSubjs = [
        "Hello 世界 Ω123 αβγ 0xDEADbeef 😀😀😁 cafe\u0301 café",
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz Ω99 日本語 🚀 12345",
        "\u212a \u017f K k S s \uD83D \uDE00 😀",
        "ASCII_only_1234567890_no_unicode_here_at_all",
    ];
    for (const src of uPatterns) {
        for (const subj of uSubjs) {
            for (const fl of ["u", "gu", "iu", "giu", "du", "dgu"]) {
                if (checkScenario(a, "tier5_u", src, fl, subj)) ok++;
            }
        }
    }

    // UnicodeSets /v patterns (nested classes, &&, --, \q{}, properties of strings, lookbehind)
    const vPatterns = [
        "[[a-z][0-9]]+",
        "[[a-z]&&[c-g]]+",
        "[[a-z]--[aeiou]]+",
        "[\\p{ASCII}&&\\p{Decimal_Number}]+",
        "[\\p{ASCII_Hex_Digit}--[a-fA-F]]+",
        "[\\w&&[^0-9_]]+",
        "[\\p{Script=Greek}--[αβ]]+",
        "\\p{RGI_Emoji}",
        "\\p{Basic_Emoji}",
        "\\p{RGI_Emoji_Flag_Sequence}",
        "\\p{RGI_Emoji_ZWJ_Sequence}",
        "[\\p{RGI_Emoji}--\\q{🇺🇸|🇬🇧}]",
        "[\\q{abc|ab|a|}]",
        "[\\q{👨‍👩‍👧‍👦|🚀|👍🏽|x}]",
        "[\\q{a\\-b|c\\==d}]",
        "[a-z]+-[0-9]+",
        "a==b|c::d",
        "(?<=\\p{RGI_Emoji})[A-Z]",
        "(?<!\\p{RGI_Emoji_Flag_Sequence})X",
        "[[[a-z]&&[a-m]]--[aeiou]]+",
        "[^\\p{ASCII_Hex_Digit}]+",
    ];
    const vSubjs = [
        "abcdefg12345 AEIOU bcdfg αβγδ 0123456789abcdef",
        "hello world 👨‍👩‍👧‍👦A 🚀B 👍🏽C 🇺🇸X 🇬🇧Y 🇯🇵Z end",
        "abc ab a '' xyz 0987654321",
        "plain ascii padding ".repeat(4) + "🚀A 👨‍👩‍👧‍👦B 🇯🇵X",
    ];
    for (const src of vPatterns) {
        for (const subj of vSubjs) {
            for (const fl of ["v", "gv", "iv", "giv", "dv", "dgv"]) {
                if (checkScenario(a, "tier5_v", src, fl, subj)) ok++;
            }
        }
    }

    // ES2025 Inline Pattern Modifiers (?ims-ims:...)
    const modPatterns = [
        "(?i:foo)bar",
        "(?-i:foo)bar",
        "(?i:a(?-i:b)c)",
        "(?s:a.b)(?-s:c.d)",
        "(?m:^foo$)",
        "(?-m:^foo$)",
        "(?im-s:^hello.world$)",
        "(?is-m:^start.*?end$)",
        "(?<k>(?i:select|from|where))\\s+(?<v>(?-i:[a-z_]+))",
        "(?i:(?<tag>[a-z]+))>[^<]*<\\/(?-i:\\k<tag>>)",
        "(?i:café)(?-i:CAFÉ)",
        "(?i:k)(?-i:k)",
        "(?s:(?i:begin.+)end)",
        "(?:(?i:true|false)|(?-i:NULL))",
    ];
    const modSubjs = [
        "FOObar foobar FOOBAR AbC ABC a\nb c\nd a\nb cxd",
        "prefix\nFOO\nsuffix\nHELLO_WORLD\nstart\nmid\nend",
        "SELECT my_col FROM users WHERE active <DIV>hi</DIV> <div>ok</div>",
        "CAFÉCAFÉ caféCAFÉ \u212ak Kk true TRUE NULL null",
    ];
    for (const src of modPatterns) {
        for (const subj of modSubjs) {
            for (const fl of ["", "g", "i", "m", "s", "ims", "gu", "giu", "gv", "dg"]) {
                if (fl.includes("v") && src.includes("\\s")) continue;
                if (checkScenario(a, "tier5_mod", src, fl, subj)) ok++;
            }
        }
    }

    // Exact semantic ground-truth assertions for /v and inline modifiers
    checkScenario(a, "tier5_exact", "[\\=\\&\\!\\#\\~\\%\\,\\:\\;\\<\\>\\@\\`]+", "v", "=&!#~%,:;<>@`", { expectFirst: "=&!#~%,:;<>@`", fullMethods: true });
    checkScenario(a, "tier5_exact", "[a-z]+-[0-9]+", "v", "abc-123", { expectFirst: "abc-123", fullMethods: true });
    checkScenario(a, "tier5_exact", "[\\q{a\\-b|c\\==d}]", "v", "a-b", { expectFirst: "a-b", fullMethods: true });
    checkScenario(a, "tier5_exact", "[\\q{a\\-b|c\\==d}]", "v", "c==d", { expectFirst: "c==d", fullMethods: true });
    checkScenario(a, "tier5_exact", "(?i:foo)(?-i:bar)", "", "FOObar", { expectMatch: true, fullMethods: true });
    checkScenario(a, "tier5_exact", "(?i:foo)(?-i:bar)", "", "FOOBAR", { expectMatch: false, fullMethods: true });
    checkScenario(a, "tier5_exact", "(?-i:foo)", "i", "FOO", { expectMatch: false, fullMethods: true });
    checkScenario(a, "tier5_exact", "(?-i:foo)", "i", "foo", { expectMatch: true, fullMethods: true });
    checkScenario(a, "tier5_exact", "[\\q{abc|ab|a}]", "v", "abc", { expectFirst: "abc", fullMethods: true });
    checkScenario(a, "tier5_exact", "[\\p{RGI_Emoji}--\\q{🇺🇸}]", "gv", "🇺🇸🚀", { expectFirst: "🚀", fullMethods: true });
    a.ok(ok >= 1200, `tier5 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 6: Kitchen-Sink Compound Real-World Patterns (4..8 Features in 1 RegExp)
// ============================================================================
t.test("tier6: multi-feature compound real-world patterns (~1,500 scenarios)", (a) => {
    let ok = 0;

    const compoundSpecs = [
        {
            name: "kv_quoted_escaped_lookaround_backref",
            variants: [
                "(?<=^|[,\\s])(?<k>[a-zA-Z_][\\w.-]{0,15})\\s*=\\s*(?:(?<q>[\"'])(?<vq>(?:\\\\.|(?!\\k<q>)[^\\\\])*)\\k<q>|(?<vu>[^,\\s\"']+))(?=$|[,\\s])",
                "(?<=^|[,;\\s])(?<k>[a-z_][a-z0-9_]{0,12})\\s*[:=]\\s*(?:(?<q>[\"'])(?<val>(?:\\\\.|[^\\\\\"'])*)\\k<q>|(?<val>[^,;\\s\"']+))",
            ],
            flags: ["g", "gi", "gu", "dg", "dgu", "gm"],
            subjects: [
                "a=1, b=\"hello \\\"world\\\"\", c='it\\'s ok', d=plain_val",
                "host=\"db.prod.local\" port=5432 user='admin' tls=true empty=\"\"",
                "   key_1: \"a,b;c\", key_2='x=y', bad==, k3=42   ",
                "x=".repeat(3) + "\"val\" " + "k_long_name='café 🚀 中' z=99",
            ],
        },
        {
            name: "uri_modifier_ipv6_named_lookahead",
            variants: [
                "(?<=^|\\s)(?<scheme>(?i:https?|ftp|ws|wss)):\\/\\/(?:(?<user>[\\w.-]+)(?::(?<pass>[^@\\s]+))?@)?(?<host>(?:\\[[0-9a-fA-F:]+\\]|[a-zA-Z0-9-]+(?:\\.[a-zA-Z0-9-]+)+))(?::(?<port>\\d{1,5}))?(?<path>\\/[^\\s?#]*)?(?:\\?(?<query>[^\\s#]*))?(?=#|\\s|$)",
                "\\b(?<scheme>(?i:https?|ws)):\\/\\/(?<host>[a-z0-9-]+(?:\\.[a-z0-9-]+)+)(?::(?<port>\\d{1,5}))?(?<path>\\/[^\\s?#]*)?",
            ],
            flags: ["g", "gu", "gm", "dg", "dgu"],
            subjects: [
                "visit HTTPS://user:pw@api.example.com:8443/v1/items?a=1&b=2#top and ftp://[::1]:21/pub",
                "ws://chat.local.dev/room/42 wss://10.0.0.1:443/s?t=ok http://bad_host/x",
                "no urls in this padded string 0123456789012345678901234567890123456789",
                "line1\nhttp://a.b.c/p\nFTP://files.net:2121/dir/f.zip?dl=1\n",
            ],
        },
        {
            name: "structured_log_dup_named_modifier",
            variants: [
                "^(?<ts>\\d{4}-\\d{2}-\\d{2}[T ]\\d{2}:\\d{2}:\\d{2}(?:\\.\\d{1,6})?(?:Z|[+-]\\d{2}:\\d{2})?)\\s+\\[(?<lvl>(?i:trace|debug|info|warn|error|fatal))\\]\\s+(?:(?<msg>\"(?:\\\\.|[^\"\\\\])*\")|(?<msg>[^\\n]+?))(?:\\s+ms=(?<ms>\\d+(?:\\.\\d+)?))?$",
                "(?m:^(?<lvl>(?i:info|warn|err)):\\s+(?<mod>[a-z_]+)\\[(?<id>\\d+)\\]\\s+(?<msg>.+?)$)",
            ],
            flags: ["gm", "gmu", "dgm", "dgmu"],
            subjects: [
                "2026-12-24T15:00:01.123Z [INFO] \"req ok\" ms=12.5\n2026-12-24 15:00:02+05:30 [error] db timeout ms=500",
                "INFO: net[42] connected\nwarn: gc[7] pause 3ms\nERR: vm[99] stack\nignored line",
                "2026-01-01T00:00:00Z [FATAL] \"crash \\\"here\\\"\"\nnot a log",
            ],
        },
        {
            name: "balanced_tags_backref_lazy_neg_lookahead",
            variants: [
                "<(?<tag>[a-zA-Z][a-zA-Z0-9-]*)(?<attrs>(?:\\s+[a-zA-Z_:][\\w:.-]*(?:=(?:\"[^\"]*\"|'[^']*'|[^\\s\"'=<>`]+))?)*)\\s*>(?<body](?:(?!<\\/\\k<tag>\\s*>)[\\s\\S])*?)<\\/\\k<tag>\\s*>".replace("body]", "body>"),
                "<(?<t>(?i:div|span|p|a))(?:\\s+[^>]*)?>([\\s\\S]*?)<\\/\\k<t>>",
            ],
            flags: ["g", "gi", "gu", "dg", "gs"],
            subjects: [
                "<div id=\"main\" class='box'>hello <b>world</b></div><p>next</p>",
                "<DIV>upper</DIV><span data-x=1>café 🚀</span><a href=\"/\">go</a>",
                "<unclosed>text</other><self-closing/><item>1</item><item>2</item>",
            ],
        },
        {
            name: "semver_c_sig_css_sql_compound",
            variants: [
                "(?<=^|\\s)v?(?<maj>0|[1-9]\\d*)\\.(?<min>0|[1-9]\\d*)\\.(?<pat>0|[1-9]\\d*)(?:-(?<pre>[0-9a-zA-Z-]+(?:\\.[0-9a-zA-Z-]+)*))?(?:\\+(?<bld>[0-9a-zA-Z-]+(?:\\.[0-9a-zA-Z-]+)*))?(?=$|\\s|,)",
                "\\b(?:(?:static|inline|extern|const)\\s+)*(?<ret>[a-zA-Z_]\\w*(?:\\s*\\*)*)\\s+(?<fn>[a-zA-Z_]\\w*)\\s*\\((?<args>[^()]{0,64})\\)(?=\\s*[;{])",
                "(?<=^|[\\s:,])(?:#(?<hex>[0-9a-fA-F]{8}|[0-9a-fA-F]{6}|[0-9a-fA-F]{3})|(?i:rgba?)\\(\\s*(?<r>\\d{1,3})\\s*,\\s*(?<g>\\d{1,3})\\s*,\\s*(?<b>\\d{1,3})(?:\\s*,\\s*(?<a>0|1|0?\\.\\d+))?\\s*\\))",
                "(?i:\\b(?<op>select|delete)\\b)\\s+(?<cols>[\\w.*,\\s]+?)\\s+(?i:\\bfrom\\b)\\s+(?<tbl>[a-zA-Z_]\\w*)(?:\\s+(?i:\\bwhere\\b)\\s+(?<cond>[^;]+))?(?=;|$)",
            ],
            flags: ["g", "gm", "gu", "dg", "dgm"],
            subjects: [
                "v1.2.3 0.0.1-alpha.1+build.42 2.10.0-rc.1, bad 01.2.3",
                "static inline const char* parse_tok(int a, char* b) { return 0; } void f(void);",
                "color: #ff00aa, bg: #abc, border: RGB(255, 128, 0), shadow: rgba(10, 20, 30, 0.5)",
                "SELECT id, name FROM users WHERE active = 1; delete * from tmp;",
            ],
        },
        {
            name: "unicode_v_compound_emoji_setdiff",
            variants: [
                "(?<=^|\\s)(?<em1>[\\p{RGI_Emoji}--\\q{🇺🇸|🇬🇧}])(?<word>[\\p{Letter}&&[^aeiouAEIOU]]+)(?:-(?<num>[\\p{ASCII}&&\\p{Decimal_Number}]+))?(?=$|\\s)",
                "(?<tok>[\\q{👨‍👩‍👧‍👦|👍🏽|🚀}]|[\\p{Script=Han}]+|[\\p{ASCII_Hex_Digit}--[a-fA-F]]{2,6})",
                "(?<=\\p{RGI_Emoji})(?<id>[\\p{ID_Start}][\\p{ID_Continue}]{0,12})(?=(?i:end|ok)|$)",
            ],
            flags: ["gv", "giv", "dgv", "dgiv"],
            subjects: [
                "🚀bcdf-123 🇺🇸skip 👨‍👩‍👧‍👦xyz-99 👍🏽日本語 012345 deadbeef",
                "padding ".repeat(6) + "🚀fooOK 👍🏽barEND 👨‍👩‍👧‍👦baz 987654 中文",
                "🇬🇧nope 🇯🇵qrt-7 🚀αβγ-00",
            ],
        },
    ];

    for (const sp of compoundSpecs) {
        for (const src of sp.variants) {
            for (const fl of sp.flags) {
                for (const subj of sp.subjects) {
                    if (checkScenario(a, "tier6_" + sp.name, src, fl, subj)) ok++;
                }
            }
        }
    }

    // Parametric compound builder: combine 5 orthogonal layers in 1 regex:
    // [LeadAnchor/Lookbehind] + [Named/ModifierPrefix] + [QuantifiedBody] + [Alt/Backref] + [TrailLookahead]
    const leads = ["", "^", "\\b", "(?<=^|\\s)", "(?<!_)"];
    const heads = ["(?<h>(?i:ab|cd))", "(?<h>[a-z]{2})", "(?:(?<h>x\\d)|(?<h>y\\d))"];
    const bodies = ["[0-9]+", "\\w{1,4}?", "[^\\s,;]+?", "(?s:.{1,3})"];
    const tails = ["(?=$|\\s|,)", "(?!\\d)", "\\b", ""];
    const cFlags = ["g", "gm", "gu", "dg", "dgm"];
    const cSubjs = [
        "AB123, cd_xy x1foo y2bar _ab99\ncd42 a1b2",
        "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz AB999 cd77 x3abc y4def",
        "ab1\ncd2 x5z y6w abcd_1234, cd00",
    ];
    for (let i = 0; i < leads.length; i++) {
        for (let j = 0; j < heads.length; j++) {
            for (let k = 0; k < bodies.length; k++) {
                for (let m = 0; m < tails.length; m++) {
                    const src = leads[i] + heads[j] + bodies[k] + tails[m];
                    const fl = cFlags[(i + j + k + m) % cFlags.length];
                    const subj = cSubjs[(i * 3 + j + k * 2 + m) % cSubjs.length];
                    if (checkScenario(a, "tier6_combo", src, fl, subj)) ok++;
                    // Pair with a second subject and sticky or indices flag
                    const fl2 = cFlags[(i + j + k + m + 2) % cFlags.length];
                    const subj2 = cSubjs[(i + j * 2 + k + m + 1) % cSubjs.length];
                    if (checkScenario(a, "tier6_combo2", src, fl2, subj2)) ok++;
                }
            }
        }
    }
    a.ok(ok >= 700, `tier6 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 7: Seeded Compositional AST Grammar Generator (4,000+ scenarios)
// ============================================================================
t.test("tier7: compositional AST generator across all JS RegExp features (4,400 scenarios)", (a) => {
    const rnd = makeSeed(0x20261224);
    const ri = (n) => rnd() % n;
    const pick = (arr) => arr[ri(arr.length)];

    const LEAF_STD = [
        "a", "b", "c", "1", "ab", "xy", ".", "\\d", "\\w", "\\s", "\\D", "\\W", "\\S",
        "[abc]", "[^abc]", "[a-c0-2]", "[a-f0-9]", "[^,\\n]",
    ];
    const LEAF_U = [
        "\\p{L}", "\\p{Nd}", "\\u{1F600}", "[\\u{1F600}-\\u{1F602}]", "café", "中",
    ];
    const LEAF_V = [
        "[[a-z]&&[a-f]]", "[[a-z]--[aeiou]]", "\\p{RGI_Emoji}", "[\\q{ab|a|🚀}]",
    ];
    const QUANTS = ["", "", "*", "+", "?", "*?", "+?", "??", "{2}", "{1,3}", "{0,2}"];
    const MODS = ["i", "-i", "s", "-s", "m", "is", "im-s"];

    // Generate [src, starOracle] pair with strict quantifier-depth <= 1 (zero catastrophic backtracking!)
    function genExpr(mode, depth, st, inQuant) {
        const nAlts = (depth === 0 && ri(3) === 0) ? (2 + ri(3)) : (depth < 2 && ri(4) === 0 ? 2 : 1);
        const srcs = [], stars = [];
        for (let ai = 0; ai < nAlts; ai++) {
            const parts = 1 + ri(depth === 0 ? 4 : 3);
            let s = "", o = "";
            for (let pi = 0; pi < parts; pi++) {
                const kind = ri(100);
                let ps = "", po = "", canQuant = false;
                if (kind < 38) {
                    const pool = (mode === "v" && ri(2) === 0) ? LEAF_V
                        : (mode !== "" && ri(3) === 0) ? LEAF_U : LEAF_STD;
                    const lf = pick(pool);
                    ps = lf;
                    const isSingle = lf.length === 1 || lf.startsWith("\\") || lf.startsWith("[");
                    const q = !inQuant ? pick(QUANTS) : "";
                    if (q) {
                        ps = lf + q;
                        po = (isSingle && (q === "*" || q === "+")) ? ("(?:" + lf + "|(?!))" + q) : (lf + q);
                    } else {
                        po = lf;
                    }
                } else if (kind < 50 && depth < 2) {
                    st.caps++;
                    const willQuant = !inQuant && ri(4) === 0;
                    const [cs, co] = genExpr(mode, depth + 1, st, inQuant || willQuant);
                    ps = "(" + cs + ")"; po = "(" + co + ")";
                    canQuant = willQuant;
                } else if (kind < 62 && depth < 2 && st.named < 4) {
                    const nm = "g" + (++st.named);
                    st.caps++;
                    st.names.push(nm);
                    const willQuant = !inQuant && ri(4) === 0;
                    const [cs, co] = genExpr(mode, depth + 1, st, inQuant || willQuant);
                    ps = "(?<" + nm + ">" + cs + ")"; po = "(?<" + nm + ">" + co + ")";
                    canQuant = willQuant;
                } else if (kind < 72 && depth < 2) {
                    const mod = pick(MODS);
                    const willQuant = !inQuant && ri(4) === 0;
                    const [cs, co] = genExpr(mode, depth + 1, st, inQuant || willQuant);
                    ps = "(?" + mod + ":" + cs + ")"; po = "(?" + mod + ":" + co + ")";
                    canQuant = willQuant;
                } else if (kind < 80 && depth < 2) {
                    const [cs, co] = genExpr(mode, depth + 1, st, true);
                    const dir = pick(["(?=", "(?!", "(?<=", "(?<!"]);
                    ps = dir + cs + ")"; po = dir + co + ")";
                } else if (kind < 88 && st.caps > 0 && !inQuant) {
                    if (st.names.length > 0 && ri(2) === 0) {
                        const nm = pick(st.names);
                        ps = "\\k<" + nm + ">"; po = ps;
                    } else {
                        const ref = 1 + ri(st.caps);
                        ps = "\\" + ref; po = ps;
                    }
                } else if (kind < 95) {
                    ps = pick(["\\b", "\\B"]); po = ps;
                } else {
                    const willQuant = !inQuant && ri(3) === 0;
                    const [cs, co] = genExpr(mode, depth + 1, st, true);
                    ps = "(?:" + cs + ")"; po = "(?:" + co + ")";
                    canQuant = willQuant;
                }
                if (canQuant) {
                    const q = pick(["?", "{1,2}", "*?", "+?"]);
                    ps += q; po += q;
                }
                s += ps; o += po;
            }
            srcs.push(s); stars.push(o);
        }
        let s = srcs.join("|"), o = stars.join("|");
        if (depth === 0) {
            if (ri(8) === 0) { s = "^" + s; o = "^" + o; }
            if (ri(8) === 0) { s = s + "$"; o = o + "$"; }
        }
        return [s, o];
    }

    const ALPH_8 = ["a", "b", "c", "A", "B", "1", "2", "x", "y", " ", ",", "\n", "_", "-"];
    const ALPH_W = ["a", "b", "c", "1", " ", "\n", "café", "中", "😀", "🚀", "\uD83D", "\uDE00", "\u212a"];
    function genSubj(longMode, wideMode) {
        const alph = wideMode ? ALPH_W : ALPH_8;
        const len = longMode ? (34 + ri(12)) : (ri(12));
        let s = "";
        for (let i = 0; i < len; i++) s += pick(alph);
        return s;
    }

    const FLAGS_STD = ["", "g", "i", "m", "s", "y", "gi", "gm", "gs", "dg", "dgi"];
    const FLAGS_U = ["u", "gu", "iu", "giu", "gsu", "du", "dgu", "yu"];
    const FLAGS_V = ["v", "gv", "iv", "giv", "dgv", "yv"];

    let ok = 0;
    for (let i = 0; i < 2200; i++) {
        const mode = (i % 5 === 0) ? "v" : (i % 3 === 0 ? "u" : "");
        const fl = mode === "v" ? pick(FLAGS_V) : (mode === "u" ? pick(FLAGS_U) : pick(FLAGS_STD));
        const st = { caps: 0, named: 0, names: [] };
        const [src, starSrc] = genExpr(mode, 0, st, false);
        // Verify compile succeeds (or both throw SyntaxError)
        try {
            new RegExp(src, fl);
        } catch (e) {
            a.eq(e.name, "SyntaxError", `unexpected error compiling /${src}/${fl}: ${e}`);
            continue;
        }
        const quantCount = (src.match(/[*+?]|\{\d/g) || []).length;
        const sShort = genSubj(false, mode !== "" || (i & 3) === 0);
        const sLong = genSubj(quantCount <= 3, mode !== "" || (i & 1) === 0);
        const starOpt = (starSrc !== src) ? { starOracle: starSrc } : null;
        if (checkScenario(a, "tier7_short", src, fl, sShort, starOpt)) ok++;
        if (checkScenario(a, "tier7_long", src, fl, sLong, starOpt)) ok++;
    }
    a.ok(ok >= 4000, `tier7 checked ${ok} scenarios`);
});

// ============================================================================
// Tier 8: Stateful lastIndex, compile() Eviction, GC Liveness, Flags & Errors
// ============================================================================
t.test("tier8: lastIndex, compile eviction, GC liveness, flag getters & compile errors (~600 scenarios)", (a) => {
    let ok = 0;

    // 8a: Parametric lastIndex sweep across /g, /y, /gy, /gu, /gv, /yu with astral pairs & lone surrogates
    const liSubjects = [
        "", "a", "ab", "😀", "a😀b🚀c", "\uD83D\uDE00\uD83Dx\uDE00", "foo\nbar",
    ];
    const liPatterns = ["", "(?:)", "a*", "a", ".", "😀", "\\p{L}*", "\\b"];
    const liFlags = ["g", "y", "gy", "gu", "yu", "gv", "yv"];
    for (const pat of liPatterns) {
        for (const fl of liFlags) {
            if (pat.includes("\\p{") && !fl.includes("u") && !fl.includes("v")) continue;
            for (const subj of liSubjects) {
                if (checkScenario(a, "tier8_li", pat, fl, subj)) ok++;
            }
        }
    }

    // 8b: Negative / out-of-range / fractional lastIndex values
    for (const startLi of [-5, -1, 0, 1, 2, 1.9, 100]) {
        for (const fl of ["g", "y", "gu", "yu"]) {
            totalScenarios++;
            tierCounts.tier8_li_edge = (tierCounts.tier8_li_edge || 0) + 1;
            const re = new RegExp("a|😀", fl);
            const ore = new RegExp(NO_PF_L + "a|😀" + NO_PF_R, fl);
            re.lastIndex = startLi; ore.lastIndex = startLi;
            const m1 = re.exec("ba😀a"), m2 = ore.exec("ba😀a");
            a.eq(m1 ? m1[0] : null, m2 ? m2[0] : null, `lastIndex=${startLi} /${fl}`);
            a.eq(re.lastIndex, ore.lastIndex, `post lastIndex=${startLi} /${fl}`);
            ok++;
        }
    }

    // 8c: RegExp.prototype.compile cache eviction across group counts 1..16 (same & differing counts)
    for (let n = 1; n <= 16; n++) {
        totalScenarios++;
        tierCounts.tier8_compile = (tierCounts.tier8_compile || 0) + 1;
        const p1 = Array.from({ length: n }, (_, i) => `(?<a${i}>${i % 10})`).join("");
        const p2 = Array.from({ length: n }, (_, i) => `(?<b${i}>${i % 10})`).join("");
        const inp = Array.from({ length: n }, (_, i) => String(i % 10)).join("");
        const r1 = new RegExp(p1);
        for (let k = 0; k < 64; k++) new RegExp("ev_" + n + "_" + k);
        const m1 = r1.exec(inp);
        a.ok(m1 && m1.groups && m1.groups.a0 === "0", `compile n=${n} initial`);
        r1.compile("z");
        const r2 = new RegExp(p2);
        const m2 = r2.exec(inp);
        a.ok(m2 && m2.groups && !("a0" in m2.groups) && m2.groups.b0 === "0", `compile n=${n} evicted`);
        ok++;
    }

    // 8d: re_groups_cache GC liveness under allocation pressure
    {
        totalScenarios++;
        tierCounts.tier8_gc = (tierCounts.tier8_gc || 0) + 1;
        const r1 = /(?<k1>[a-z]+)-(?<k2>\d+)/;
        r1.exec("abc-123");
        let gcOk = true;
        for (let round = 0; round < 12; round++) {
            let r2 = new RegExp(r1);
            r2.self = r2;
            r2.buf = new Uint8Array(16 * 1024);
            r2 = null;
            for (let k = 0; k < 200; k++) {
                const m = r1.exec("abc-123");
                if (!m || !m.groups || m.groups.k1 !== "abc" || m.groups.k2 !== "123") {
                    gcOk = false;
                    break;
                }
            }
            if (!gcOk) break;
        }
        a.ok(gcOk, "re_groups_cache stays valid across mid-exec GC");
        ok++;
    }

    // 8e: All 8 RegExp.prototype flag getters observed by Symbol.match / replace / split
    for (const fn of ["hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode", "unicodeSets", "sticky"]) {
        totalScenarios++;
        tierCounts.tier8_proto = (tierCounts.tier8_proto || 0) + 1;
        const orig = Object.getOwnPropertyDescriptor(RegExp.prototype, fn);
        let hits = 0;
        Object.defineProperty(RegExp.prototype, fn, {
            get() { hits++; return orig.get.call(this); },
            configurable: true,
        });
        try {
            RegExp.prototype[Symbol.match].call(/a/g, "aaa");
            a.ok(hits > 0, `Symbol.match observed RegExp.prototype.${fn}`);
        } finally {
            Object.defineProperty(RegExp.prototype, fn, orig);
        }
        ok++;
    }

    // 8f: Parametric SyntaxError compile-rejection matrix (never crash, always SyntaxError)
    const badPatterns = [
        ["(", ""], [")", ""], ["[a-", ""], ["[z-a]", ""], ["*a", ""], ["+a", ""], ["?a", ""],
        ["a{3,2}", ""], ["a{,2}", "u"], ["\\1", "u"], ["\\k<a>", "u"], ["(?<1a>x)", ""],
        ["(?<a>x)(?<a>y)", ""], ["(?<a-b>x)", ""], ["\\p{Invalid_Prop}", "u"],
        ["\\p{RGI_Emoji}", "u"], ["[^\\p{RGI_Emoji}]", "v"], ["[a--]", "v"], ["[a&&]", "v"],
        ["[a--b&&c]", "v"], ["[a[b]", "v"], ["\\c", "u"], ["\\u{110000}", "u"], ["\\u123", "u"],
        ["(?ii:a)", ""], ["(?i-i:a)", ""], ["(?-:a)", ""], ["(?x:a)", ""], ["(?g:a)", ""],
        ["(?u:a)", ""], ["(?d:a)", ""], ["(?y:a)", ""], ["a", "uv"], ["a", "gg"], ["a", "z"],
        ["(?<=a)+", "u"], ["(?=a)*", "u"], ["[\\w-a]", "u"], ["\\q{a}", "u"], ["\\q{a}", "v"],
    ];
    for (const [src, fl] of badPatterns) {
        totalScenarios++;
        tierCounts.tier8_syntax = (tierCounts.tier8_syntax || 0) + 1;
        let errName = null;
        try { new RegExp(src, fl); } catch (e) { errName = e.name; }
        a.eq(errName, "SyntaxError", `expected SyntaxError for /${src}/${fl}, got ${errName}`);
        ok++;
    }
    a.ok(ok >= 350, `tier8 checked ${ok} scenarios`);
});

t.test("summary: total scenario count >= 10,000", (a) => {
    a.ok(totalScenarios >= 10000, `total scenarios ${totalScenarios} < 10000`);
    print(`test_regexp_parametric: total=${totalScenarios} scenarios (` +
        Object.entries(tierCounts).map(([k, v]) => `${k}=${v}`).join(", ") + ")");
});

await t.run();
