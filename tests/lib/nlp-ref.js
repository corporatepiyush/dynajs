// tests/lib/nlp-ref.js -- the independent reference for dyna:nlp suites: tiktoken's algorithm written in plain JS
// (Map from token bytes to rank, the real split regexes of tiktoken_ext/openai_public.py on the engine's RegExp with
// \s replaced by Unicode White_Space, tiktoken's byte_pair_merge) and helpers to build small .tiktoken vocabularies.
import * as file from "dyna:file";
import * as sys from "dyna:sys";

export const UGC = sys.getEnv("DYNA_UGC") || ".agent-work/ugc";
export const VOCAB = { cl100k_base: UGC + "/cl100k_base.tiktoken", o200k_base: UGC + "/o200k_base.tiktoken" };
export const SHA = {
    cl100k_base: "223921b76ee99bde995b7ff738513eef100fb51d18c93597a113bcffe865b2a7",
    o200k_base: "446a9538cb6c348e3516120d7c08b09f57c36495e2acfffe59a5bf8b0cfb1a2d",
};

export function haveVocab(name) {
    try { file.readFile(VOCAB[name], { bytes: true }); return true; } catch (e) { return false; }
}

const WS = "\\x09-\\x0d\\x20\\x85\\xa0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000";
const UP = "[\\p{Lu}\\p{Lt}\\p{Lm}\\p{Lo}\\p{M}]";
const LO = "[\\p{Ll}\\p{Lm}\\p{Lo}\\p{M}]";
const C2 = "(?i:'s|'t|'re|'ve|'m|'ll|'d)";
export const PATTERNS = {
    cl100k_base: "'(?i:[sdmt]|ll|ve|re)|[^\\r\\n\\p{L}\\p{N}]?\\p{L}+|\\p{N}{1,3}| ?[^" + WS + "\\p{L}\\p{N}]+[\\r\\n]*|[" + WS + "]+$|[" + WS + "]*[\\r\\n]|[" + WS + "]+(?![^" + WS + "])|[" + WS + "]",
    o200k_base: "[^\\r\\n\\p{L}\\p{N}]?" + UP + "*" + LO + "+" + C2 + "?|[^\\r\\n\\p{L}\\p{N}]?" + UP + "+" + LO + "*" + C2 + "?|\\p{N}{1,3}| ?[^" + WS + "\\p{L}\\p{N}]+[\\r\\n/]*|[" + WS + "]*[\\r\\n]+|[" + WS + "]+(?![^" + WS + "])|[" + WS + "]+",
};

const latin = (u8) => { let s = ""; for (let i = 0; i < u8.length; i += 4096) s += String.fromCharCode.apply(null, u8.subarray(i, i + 4096)); return s; };

export function parseTiktoken(bytes) {
    const text = new TextDecoder().decode(bytes);
    const ranks = new Map(), byRank = [];
    for (const line of text.split("\n")) {
        if (!line) continue;
        const [b64, r] = line.split(" ");
        const bin = atob(b64);
        ranks.set(bin, Number(r));
        byRank[Number(r)] = bin;
    }
    return { ranks, byRank };
}

export function refBpe(ranks, piece) {
    const whole = ranks.get(piece);
    if (whole !== undefined) return [whole];
    const starts = [];
    for (let i = 0; i < piece.length; i++) starts.push(i);
    for (;;) {
        let best = Infinity, bi = -1;
        for (let i = 0; i + 1 < starts.length; i++) {
            const end = i + 2 < starts.length ? starts[i + 2] : piece.length;
            const r = ranks.get(piece.slice(starts[i], end));
            if (r !== undefined && r < best) { best = r; bi = i; }
        }
        if (bi < 0) break;
        starts.splice(bi + 1, 1);
    }
    return starts.map((s, i) => ranks.get(piece.slice(s, i + 1 < starts.length ? starts[i + 1] : piece.length)));
}

export function makeRef(name, bytes) {
    const { ranks, byRank } = parseTiktoken(bytes);
    const re = new RegExp(PATTERNS[name], "gu");
    const enc = new TextEncoder();
    return {
        ranks,
        byRank,
        pieces(text) { return Array.from(text.matchAll(re), (m) => m[0]); },
        encode(text) {
            const out = [];
            for (const p of this.pieces(text)) for (const id of refBpe(ranks, latin(enc.encode(p)))) out.push(id);
            return out;
        },
    };
}

export function b64(u8) { return btoa(latin(u8)); }

export function tiktokenText(tokens, opts = {}) {
    const eol = opts.crlf ? "\r\n" : "\n";
    const enc = new TextEncoder();
    const lines = tokens.map((t, i) => b64(typeof t === "string" ? enc.encode(t) : t) + " " + (opts.ranks ? opts.ranks[i] : i));
    return lines.join(eol) + (opts.noFinalNewline ? "" : eol);
}

export function byteTokens() {
    const t = [];
    for (let i = 0; i < 256; i++) t.push(Uint8Array.of(i));
    return t;
}

export function tinyVocab(merges, opts) {
    return new TextEncoder().encode(tiktokenText([...byteTokens(), ...merges], opts));
}

export class Rng {
    constructor(seed) { this.s = BigInt(seed) & 0xffffffffffffffffn; }
    next() {
        this.s = (this.s + 0x9e3779b97f4a7c15n) & 0xffffffffffffffffn;
        let z = this.s;
        z = ((z ^ (z >> 30n)) * 0xbf58476d1ce4e5b9n) & 0xffffffffffffffffn;
        z = ((z ^ (z >> 27n)) * 0x94d049bb133111ebn) & 0xffffffffffffffffn;
        return Number((z ^ (z >> 31n)) >> 11n) / 2 ** 53;
    }
    below(n) { return Math.floor(this.next() * n); }
    pick(a) { return a[this.below(a.length)]; }
}

export function corpusFiles(max) {
    const out = [];
    for (const f of ["README.md", "CHANGELOG.md", "src/modules/nlp/nlp.d.ts", "src/modules/ml/ml.d.ts", "src/modules/vec/vec.d.ts", "src/modules/structures/structures.d.ts", "src/modules/crypto/crypto.d.ts", "docs/ERRORS.md"]) {
        try { out.push(file.readFile(f)); } catch (e) {}
    }
    const all = out.join("\n");
    return max ? all.slice(0, max) : all;
}
