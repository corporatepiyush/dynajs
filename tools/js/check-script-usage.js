// tools/js/check-script-usage.js: every tool script starts with a usage header.
// Scanned: tools/**/*.js|sh|awk, build.sh, install.sh, tests/ctest/*.sh. Within its first 12 lines (the shebang excluded) a script
// needs a comment line that says "usage" or shows an invocation (./dynajs tools/NAME, dash/bash/sh FILE, gawk -f FILE, ./build.sh),
// or, for a file that is only imported or included, the line "// library: imported by X" ("# library: included by X" in sh and awk).
// The self-test runs first: a planted script without a header must be reported, planted ones with a header or a library line must pass.
//
//     ./dynajs tools/js/check-script-usage.js [ROOT]      exit 0 when clean, 1 with the list of offenders, 2 when the self-test fails
//     ./dynajs tools/js/check-script-usage.js selftest    only the self-test
import { walk, join, exists, relpath, readText } from "./pyshim.js";
import * as sys from "dyna:sys";

const HEAD_LINES = 12;
const COMMENT = /^\s*(?:\/\/+|#+|\/\*+|\*+)\s?/;
const LIBRARY = /^(?:library: (?:imported|included) by \S)/;
const USAGE = /\busage\b/i;
const INVOKE = [
    /^(?:\$ )?(?:\.\/dynajs|dynajs|dash|bash|sh|gawk\s+-f)\s+\S/,
    /^(?:\$ )?[\w.\/-]+\.(?:sh|js)(?:\s+(?:[\[<(|]|-{1,2}[A-Za-z]|[A-Z][A-Z0-9_.]*(?:\s|$)|[a-z]+\||[a-z]+\s+[A-Z\[<])|\s{2,}\S)/,
    /(?:\.\/dynajs|dash|bash|gawk\s+-f)\s+(?:tools|tests)\/\S|\.\/(?:build|install)\.sh\b/,
];

export function hasUsageHeader(text) {
    const lines = text.split("\n").slice(0, HEAD_LINES);
    for (let i = 0; i < lines.length; i++) {
        if (i === 0 && lines[i].startsWith("#!")) continue;
        if (!COMMENT.test(lines[i])) continue;
        const body = lines[i].replace(COMMENT, "").trim();
        if (LIBRARY.test(body) || USAGE.test(body) || INVOKE.some((r) => r.test(body))) return true;
    }
    return false;
}

export function scan(files) {
    return files.filter((f) => !hasUsageHeader(f.text)).map((f) => f.path);
}

export function selftest() {
    const planted = [
        { path: "none.js", text: "import * as sys from \"dyna:sys\";\nsys.exit(0);\n", want: false },
        { path: "none.sh", text: "#!/usr/bin/env dash\nset -e\necho hi\n", want: false },
        { path: "prose.awk", text: "# counts the lines\n# of a file\nBEGIN { n = 0 }\n", want: false },
        { path: "code.js", text: "let usage = 1;\nconst x = \"./dynajs tools/a.js x\";\n", want: false },
        { path: "late.sh", text: "#!/usr/bin/env dash\n" + "# x\n".repeat(11) + "# usage: late.sh\n", want: false },
        { path: "usage.js", text: "// tools/a.js: does a thing\n// Usage: a.js [N]\nlet x;\n", want: true },
        { path: "invoke.js", text: "// does a thing\n//   ./dynajs tools/invoke.js [N]\n", want: true },
        { path: "invoke.sh", text: "#!/usr/bin/env dash\n# dash tools/invoke.sh FILE\nset -e\n", want: true },
        { path: "invoke.awk", text: "# gawk -f tools/invoke.awk -- FILE\nBEGIN { }\n", want: true },
        { path: "lib.js", text: "// library: imported by tools/a.js\nexport const x = 1;\n", want: true },
        { path: "lib.awk", text: "# library: included by tools/a.awk\nfunction f() { }\n", want: true },
    ];
    const got = new Set(scan(planted));
    return planted.every((p) => got.has(p.path) === !p.want);
}

function main() {
    if (scriptArgs[1] === "selftest") {
        print(selftest() ? "script-usage selftest: ok" : "FAIL: script-usage selftest");
        return selftest() ? 0 : 2;
    }
    const root = scriptArgs.length > 1 ? scriptArgs[1] : ".";
    if (!selftest()) {
        print("FAIL: check-script-usage self-test: a planted script without a header passed, or one with a header failed");
        return 2;
    }
    const paths = [];
    for (const f of ["build.sh", "install.sh"]) if (exists(join(root, f))) paths.push(f);
    for (const [base, , names] of walk(join(root, "tools")))
        for (const n of names) if (/\.(js|sh|awk)$/.test(n)) paths.push(relpath(join(base, n), root));
    for (const [base, , names] of walk(join(root, "tests", "ctest")))
        for (const n of names) if (n.endsWith(".sh")) paths.push(relpath(join(base, n), root));
    paths.sort();
    const bad = scan(paths.map((p) => ({ path: p, text: readText(join(root, p)) })));
    if (bad.length) {
        print(`FAIL: ${bad.length} of ${paths.length} scripts lack a usage header in their first ${HEAD_LINES} lines:`);
        for (const b of bad) print("  " + b);
        return 1;
    }
    print(`script-usage: ${paths.length} scripts carry a usage or library header (self-test planted ${11}, all classified right)`);
    return 0;
}

if (scriptArgs[0] && scriptArgs[0].endsWith("check-script-usage.js")) sys.exit(main());
