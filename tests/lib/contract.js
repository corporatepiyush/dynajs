// Check collector and deterministic generator for the contract suites (test_*_contract.js): one line per distinct failing check, thrown at done().
export const fails = new Map();
export let checks = 0;
export function check(name, cond, detail) {
    checks++;
    if (!cond) {
        const f = fails.get(name) || { n: 0, d: String(detail === undefined ? "" : detail).slice(0, 220) };
        f.n++;
        fails.set(name, f);
    }
}
let state = 0x9e3779b9;
export function rnd(n) { state ^= state << 13; state >>>= 0; state ^= state >>> 17; state ^= state << 5; state >>>= 0; return state % n; }
export function done(label) {
    for (const [k, v] of fails) console.log("FINDING " + k + " x" + v.n + " :: " + v.d);
    console.log(label + ": " + checks + " checks, " + fails.size + " distinct findings");
    if (fails.size) throw new Error(label + ": " + [...fails.keys()].join("; "));
}
export const err = (fn) => { try { fn(); return null; } catch (e) { return e; } };
export const rej = async (fn) => { try { await fn(); return null; } catch (e) { return e; } };
