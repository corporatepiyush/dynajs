// covers: contract c:src/dyna-nat.h c:src/dyna-nat.c -- a module's init declaration needs no config macro its call does not have
// A build without one module directory defines no macro for it; a declaration under another module's macro then
// leaves the call undeclared and the build fails.
import { suite } from "../lib/kit.js";
import { readFile } from "dyna:file";

const t = suite("test_nat_init_guards");

function guards(path, re) {
    const out = new Map(), stack = [];
    for (const line of readFile(path).split("\n")) {
        let m;
        if ((m = /^\s*#\s*(ifdef|ifndef|if)\s+(.*)$/.exec(line))) {
            const c = m[2].trim();
            stack.push(m[1] === "ifdef" ? [`defined(${c})`] : m[1] === "ifndef" ? [] : c.split("&&").map((s) => s.trim()));
        } else if (/^\s*#\s*(else|elif)\b/.test(line)) stack[stack.length - 1] = [];
        else if (/^\s*#\s*endif\b/.test(line)) stack.pop();
        else if ((m = re.exec(line))) out.set(m[1], new Set(stack.flat()));
    }
    return out;
}

t.test("each js_nat_init_X declaration holds wherever it is called", (a) => {
    const decl = guards("src/dyna-nat.h", /^int js_nat_init_(\w+)\(JSContext/);
    const call = guards("src/dyna-nat.c", /\bjs_nat_init_(\w+)\(ctx\)/);
    a.ok(call.size > 40, "calls found: " + call.size);
    for (const [name, at] of call) {
        const need = decl.get(name);
        if (!need) continue;
        const extra = [...need].filter((g) => !at.has(g));
        a.eq(extra.join(" "), "", "js_nat_init_" + name);
    }
});

await t.run();
