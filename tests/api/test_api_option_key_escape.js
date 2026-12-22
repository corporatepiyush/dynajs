// covers: contract dyna:term.* -- an unknown option key is echoed into its error with control bytes escaped
// Oracle: the escape computed here per code point (C0, DEL, C1 as \xHH), 64 UTF-8 bytes shown then "..."; plain keys are
// byte-identical to the unescaped message; a key that only matches a known one up to a NUL is refused.
import { suite } from "../lib/kit.js";
import { ansi, grid, prompt } from "dyna:term";

const t = suite("test_api_option_key_escape");

const esc = (k) => k.replace(/[\x00-\x1f\x7f-\x9f]/g, (c) => "\\x" + c.charCodeAt(0).toString(16).padStart(2, "0"));
const message = (f) => {
    try { f(); } catch (e) { return [e.constructor.name, e.message]; }
    return ["none", ""];
};
const VALID = "keepNewlines, keepTabs, visible, stripSequences";
const refuse = (key) => message(() => ansi.sanitize("x", { [key]: 1 }));

t.test("every C0, DEL and C1 code point is escaped, in native and prompt option bags", (a) => {
    for (let c = 0; c <= 0xa0; c++) {
        if (c >= 0x20 && c < 0x7f) continue;
        const key = "a" + String.fromCharCode(c) + "b";
        const [name, msg] = refuse(key);
        a.eq(name, "TypeError", "code " + c);
        a.eq(msg, `unknown option "${esc(key)}" (valid: ${VALID})`, "code " + c);
        const [pname, pmsg] = message(() => prompt.text({ message: "m", [key]: 1 }));
        a.eq(pname, "TypeError", "prompt code " + c);
        a.ok(pmsg.endsWith("unknown option " + esc(key)), "prompt code " + c + ": " + JSON.stringify(pmsg));
        a.ok(!/[\x00-\x1f\x7f-\x9f]/.test(msg + pmsg), "no control byte reaches the message, code " + c);
    }
    a.eq(refuse("\x1b]0;owned\x07")[1], `unknown option "\\x1b]0;owned\\x07" (valid: ${VALID})`);
});

t.test("plain and non-ASCII keys are echoed as they are", (a) => {
    for (const key of ["depth", "with space", "quote\"back\\slash", "é", "世界", "😀", "\xa0nbsp"])
        a.eq(refuse(key)[1], `unknown option "${key}" (valid: ${VALID})`, JSON.stringify(key));
    a.eq(message(() => new grid.Grid(2, 2, { bogus: 1 }))[1], "unknown option \"bogus\" (valid: ambiguousWide)", "an option bag of another namespace");
});

t.test("a long key is cut at 64 UTF-8 bytes on a character boundary", (a) => {
    a.eq(refuse("k".repeat(64))[1], `unknown option "${"k".repeat(64)}" (valid: ${VALID})`);
    a.eq(refuse("k".repeat(65))[1], `unknown option "${"k".repeat(64)}..." (valid: ${VALID})`);
    a.eq(refuse("k".repeat(63) + "é")[1], `unknown option "${"k".repeat(63)}..." (valid: ${VALID})`);
    a.eq(refuse("k".repeat(62) + "é" + "z")[1], `unknown option "${"k".repeat(62)}é..." (valid: ${VALID})`);
    a.eq(refuse("\x1b".repeat(100000))[1], `unknown option "${"\\x1b".repeat(64)}..." (valid: ${VALID})`);
    a.eq(refuse("k".repeat(63) + "\x9b[2J")[1], `unknown option "${"k".repeat(63)}..." (valid: ${VALID})`);
});

t.test("a NUL does not make an unknown key pass for a known one", (a) => {
    for (const key of ["keepTabs\0", "keepTabs\0x", "visible\0\0", "\0", "keep\0Tabs"]) {
        const [name, msg] = refuse(key);
        a.eq(name, "TypeError", JSON.stringify(key));
        a.eq(msg, `unknown option "${esc(key)}" (valid: ${VALID})`);
    }
    a.eq(ansi.sanitize("a\tb", { keepTabs: true }), "a\tb");
});

await t.run();
