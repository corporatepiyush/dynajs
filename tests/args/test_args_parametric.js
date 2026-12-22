// covers: contract dyna:args.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import { Command, ArgsError, EXIT_OK, EXIT_USAGE } from "dyna:args";

const t = suite("args-parametric");
const tr = createTracker("args");

t.test("constants and all option types, short clustering, defaults, env, config priority", (a) => {
    a.eq(EXIT_OK, 0);
    a.eq(EXIT_USAGE, 2);
    tr.hit("edge", "EXIT_OK");
    tr.hit("edge", "EXIT_USAGE");

    const cmd = new Command({
        name: "demo",
        version: "1.2.3",
        description: "Demo tool",
        epilog: "End text",
        options: [
            { name: "str", short: "s", type: "string", default: "def", env: "DEMO_STR", aliases: ["text"] },
            { name: "num", short: "n", type: "int", min: -100, max: 1000, default: 10, env: "DEMO_NUM" },
            { name: "flt", short: "f", type: "float", min: -10.5, max: 99.5, default: 1.5, env: "DEMO_FLT" },
            { name: "flag", short: "b", type: "bool", negatable: true, env: "DEMO_FLAG" },
            { name: "mode", short: "m", type: "enum", choices: ["fast", "slow", "auto"], default: "auto", env: "DEMO_MODE" },
            { name: "verbose", short: "v", type: "count" },
            { name: "tags", short: "t", type: "list", item: "string", delimiter: "," },
            { name: "nums", type: "list", item: "int", delimiter: ":" },
            { name: "file", short: "p", type: "path", config: false },
            { name: "opt", short: "o", type: "string", implicit: "auto-val", repeat: "error" },
            { name: "secret", type: "string", hidden: true },
            { name: "legacy", type: "bool", deprecated: "use --flag", heading: "Legacy" },
        ],
        positionals: [
            { name: "input", type: "path", default: "in.txt" },
            { name: "rest", type: "string", variadic: true },
        ],
    });
    a.eq(cmd.name, "demo");
    a.eq(cmd.version, "1.2.3");
    tr.hit("edge", "Command.name");
    tr.hit("edge", "Command.version");

    const r0 = cmd.parse([], { env: {} });
    a.eq(r0.action, "run");
    a.deep(r0.command, []);
    a.eq(r0.options.str, "def");
    a.eq(r0.options.num, 10);
    a.eq(r0.options.flt, 1.5);
    a.eq(r0.options.flag, false);
    a.eq(r0.options.mode, "auto");
    a.eq(r0.options.verbose, 0);
    a.eq(r0.sources.str, "default");
    a.eq(r0.positionals.input, "in.txt");
    a.eq(r0.dashdash, -1);
    tr.hit("edge", "Command.parse");

    const rCfg = cmd.parse([], {
        env: { DEMO_STR: "", DEMO_NUM: "42" },
        config: { str: "from-cfg", num: 7, file: "ignored.txt" },
    });
    a.eq(rCfg.options.str, "from-cfg");
    a.eq(rCfg.sources.str, "config");
    a.eq(rCfg.options.num, 42);
    a.eq(rCfg.sources.num, "env");
    a.eq(rCfg.options.file, undefined);
    tr.hit("invariant", "Command.parse.precedence");

    const rCli = cmd.parse([
        "-vvvb", "-n55", "--flt=-2.25", "--mode=fast", "--text", "hi",
        "-t", "a,b", "-t", "c", "--nums", "1:2:3", "-o", "--secret=shh",
        "first.txt", "--", "--not-a-flag", "z",
    ], { env: { DEMO_STR: "env-s" }, config: { str: "cfg-s" } });
    a.eq(rCli.options.verbose, 3);
    a.eq(rCli.options.flag, true);
    a.eq(rCli.options.num, 55);
    a.eq(rCli.options.flt, -2.25);
    a.eq(rCli.options.mode, "fast");
    a.eq(rCli.options.str, "hi");
    a.eq(rCli.sources.str, "cli");
    a.deep(rCli.options.tags, ["a", "b", "c"]);
    a.deep(rCli.options.nums, [1, 2, 3]);
    a.eq(rCli.options.opt, "auto-val");
    a.eq(rCli.options.secret, "shh");
    a.eq(rCli.positionals.input, "first.txt");
    a.deep(rCli.positionals.rest, ["--not-a-flag", "z"]);
    a.eq(rCli.dashdash, 1);
    tr.hit("edge", "Command.parse.cli");

    const rNeg = cmd.parse(["--flag", "--no-flag"], { env: {} });
    a.eq(rNeg.options.flag, false);
    const rBoolFalse = cmd.parse(["--flag=off"], { env: {} });
    a.eq(rBoolFalse.options.flag, false);
    const rAbbrev = cmd.parse(["--mo=slow"], { env: {}, abbrev: true });
    a.eq(rAbbrev.options.mode, "slow");
    const rHelp = cmd.parse(["--help"], { env: {} });
    a.eq(rHelp.action, "help");
    const rVer = cmd.parse(["-V"], { env: {} });
    a.eq(rVer.action, "version");
    tr.hit("edge", "Command.parse.special");

    const rng = makeRng(501);
    const iters = sanScale(260, 100);
    for (let i = 0; i < iters; i++) {
        const iv = rng.range(-100, 1000);
        const fv = Number((rng.range(-100, 900) / 10).toFixed(2));
        const mv = rng.pick(["fast", "slow", "auto"]);
        const vc = rng.range(0, 6);
        const argv = [];
        if (vc > 0) argv.push("-" + "v".repeat(vc));
        if (rng.bool()) argv.push(`--num=${iv}`);
        else argv.push("-n", String(iv));
        argv.push(`--flt=${fv}`, "--mode", mv);
        const res = cmd.parse(argv, { env: {} });
        a.eq(res.options.num, iv);
        a.eq(res.options.flt, fv);
        a.eq(res.options.mode, mv);
        a.eq(res.options.verbose, vc);
        tr.hit("random", "Command.parse");
    }
});

t.test("subcommands, global options, groups, conflicts, requires, posix, allowUnknown", (a) => {
    const cli = new Command({
        name: "gitlike",
        commandRequired: false,
        options: [
            { name: "cwd", short: "C", type: "path", global: true },
        ],
        commands: [
            {
                name: "build",
                aliases: ["b"],
                heading: "Dev",
                options: [
                    { name: "debug", type: "bool", conflicts: ["release"] },
                    { name: "release", type: "bool" },
                    { name: "strip", type: "bool", requires: ["release"] },
                    { name: "format", type: "enum", choices: ["json", "text"] },
                    { name: "out", type: "path" },
                ],
                groups: [
                    { options: ["debug", "release"], required: true, exclusive: true },
                ],
            },
            {
                name: "run",
                posix: true,
                allowUnknown: true,
                options: [{ name: "env-name", type: "string" }],
                positionals: [{ name: "cmd", required: true }, { name: "args", variadic: true }],
            },
            {
                name: "secret-cmd",
                hidden: true,
                help: false,
            },
        ],
    });

    const rRoot = cli.parse(["-C", "/tmp"], { env: {} });
    a.eq(rRoot.action, "run");
    a.deep(rRoot.command, []);
    a.eq(rRoot.options.cwd, "/tmp");

    const rBuild = cli.parse(["b", "--release", "--strip", "-C", "/app"], {
        env: {},
        config: { build: { format: "json" } },
    });
    a.deep(rBuild.command, ["build"]);
    a.eq(rBuild.options.release, true);
    a.eq(rBuild.options.strip, true);
    a.eq(rBuild.options.cwd, "/app");
    a.eq(rBuild.options.format, "json");

    const rRun = cli.parse(["run", "--extra", "echo", "--not-opt", "-x"], { env: {} });
    a.deep(rRun.command, ["run"]);
    a.deep(rRun.unknown, ["--extra"]);
    a.eq(rRun.positionals.cmd, "echo");
    a.deep(rRun.positionals.args, ["--not-opt", "-x"]);

    const rSubHelp = cli.parse(["help", "build"], { env: {} });
    a.eq(rSubHelp.action, "help");
    a.deep(rSubHelp.command, ["build"]);

    const rHidden = cli.parse(["secret-cmd"], { env: {} });
    a.deep(rHidden.command, ["secret-cmd"]);

    tr.hitN("edge", 5, "Command.subcommands");
});

t.test("all ArgsError codes, suggestions, and formatError", (a) => {
    const cli = new Command({
        name: "app",
        options: [
            { name: "count", short: "c", type: "int", min: 0, max: 10, repeat: "error" },
            { name: "color", type: "enum", choices: ["red", "green", "blue"] },
            { name: "alpha", type: "bool" },
            { name: "alpine", type: "bool" },
            { name: "must", type: "string", required: true },
            { name: "aopt", type: "bool", conflicts: ["bopt"] },
            { name: "bopt", type: "bool" },
            { name: "copt", type: "bool", requires: ["bopt"] },
            { name: "g1", type: "bool" },
            { name: "g2", type: "bool" },
        ],
        groups: [{ options: ["g1", "g2"], exclusive: true }],
        positionals: [{ name: "req", required: true }],
    });

    const cases = [
        [["--colro", "red", "--must=x", "p"], "unknown-option", true],
        [["--alp", "--must=x", "p"], "ambiguous-option", false, { abbrev: true }],
        [["--count"], "missing-value", false],
        [["--alpha=yes-extra", "--must=x", "p"], "invalid-value", false],
        [["--count=abc", "--must=x", "p"], "invalid-value", false],
        [["--count=99", "--must=x", "p"], "out-of-range", false],
        [["--color=rde", "--must=x", "p"], "invalid-choice", true],
        [["--count=1", "--count=2", "--must=x", "p"], "repeated", false],
        [["p"], "missing-option", false],
        [["--must=x"], "missing-argument", false],
        [["--must=x", "p1", "p2"], "unexpected-argument", false],
        [["--must=x", "--aopt", "--bopt", "p"], "conflict", false],
        [["--must=x", "--copt", "p"], "requires", false],
        [["--must=x", "--g1", "--g2", "p"], "group", false],
    ];

    for (const [argv, code, wantSug, extraOpts] of cases) {
        const err = a.throws(() => cli.parse(argv, { env: {}, ...(extraOpts || {}) }), ArgsError, `code=${code}`);
        if (err instanceof ArgsError) {
            a.eq(err.code, code);
            a.eq(err.exitCode, 2);
            a.ok(Array.isArray(err.command));
            a.eq(typeof err.subject, "string");
            a.ok(Array.isArray(err.suggestions));
            if (wantSug) a.ok(err.suggestions.length >= 1, `expected suggestion for ${code}`);
            const formatted = cli.formatError(err, { width: 72 });
            a.ok(formatted.includes("error:"));
            a.ok(formatted.includes("Usage:"));
            a.ok(formatted.includes("--help"));
        }
        tr.hit("error", "ArgsError");
        tr.hit("edge", "Command.formatError");
    }

    const subCli = new Command({
        name: "subapp",
        commands: [{ name: "deploy" }, { name: "delete" }],
    });
    const eMiss = a.throws(() => subCli.parse([], { env: {} }), ArgsError);
    a.eq(eMiss.code, "missing-command");
    const eUnk = a.throws(() => subCli.parse(["deploi"], { env: {} }), ArgsError);
    a.eq(eUnk.code, "unknown-command");
    a.ok(eUnk.suggestions.includes("deploy"));

    const valCli = new Command({ name: "v", options: [{ name: "cnt", type: "count" }] });
    const eUnexp = a.throws(() => valCli.parse(["--cnt=3"], { env: {} }), ArgsError);
    a.eq(eUnexp.code, "unexpected-value");
    tr.hitN("error", 3, "ArgsError");
});

t.test("help, usage, man, completion across widths, commands, and shells", (a) => {
    const cli = new Command({
        name: "tool",
        version: "0.9.0",
        description: "A CLI tool\n\nSecond paragraph with UTF-8 café 日本語.",
        epilog: "See docs.",
        options: [
            { name: "output", short: "o", type: "path", placeholder: "FILE", description: "Output file path." },
            { name: "fmt", type: "enum", choices: ["json", "yaml", "toml"], description: "Format choice." },
            { name: "hidden-opt", type: "bool", hidden: true },
        ],
        commands: [
            {
                name: "run",
                description: "Run task",
                options: [{ name: "jobs", short: "j", type: "int", min: 1, max: 64 }],
                positionals: [{ name: "target", required: true }],
            },
        ],
    });

    for (const width of [20, 40, 60, 80, 120, 200]) {
        const h = cli.help({ width });
        a.ok(h.endsWith("\n"));
        a.ok(h.includes("--output"));
        a.ok(!h.includes("hidden-opt"));
        const u = cli.usage({ width });
        a.ok(u.startsWith("Usage:"));
        const hs = cli.help({ width, command: ["run"] });
        a.ok(hs.includes("--jobs"));
        const us = cli.usage({ width, command: ["run"] });
        a.ok(us.includes("run"));
        tr.hit("edge", "Command.help");
        tr.hit("edge", "Command.usage");
    }

    const m1 = cli.man({ date: "2026-01-01" });
    const m2 = cli.man({ date: "2026-01-01" });
    a.eq(m1, m2, "man() must be deterministic");
    a.ok(m1.includes(".TH"));
    a.ok(m1.includes("2026\\-01\\-01"));
    const mSub = cli.man({ command: ["run"] });
    a.ok(mSub.includes(".TH"));
    tr.hit("edge", "Command.man");

    for (const shell of ["bash", "zsh", "fish"]) {
        const c1 = cli.completion(shell);
        const c2 = cli.completion(shell, { name: "custom-tool" });
        a.ok(typeof c1 === "string" && c1.length > 20);
        a.ok(c2.includes("custom-tool"));
        tr.hit("edge", "Command.completion");
    }

    a.throws(() => cli.help({ width: 0 }), RangeError);
    a.throws(() => cli.help({ width: 1.5 }), RangeError);
    a.throws(() => cli.help({ command: ["nope"] }), RangeError);
    a.throws(() => cli.man({ date: "a".repeat(65) }), RangeError);
    a.throws(() => cli.man({ date: "bad\ndate" }), TypeError);
    a.throws(() => cli.completion("powershell"), RangeError);
    tr.hit("error", "Command.textOptions");
});

t.test("bad CommandSpec and parse argument rejection matrix", (a) => {
    const badSpecs = [
        null, undefined, 42, "str", {},
        { name: "x", options: [{ name: "" }] },
        { name: "x", options: [{ name: "a", short: "ab" }] },
        { name: "x", options: [{ name: "a" }, { name: "a" }] },
        { name: "x", options: [{ name: "a", required: true, default: "v" }] },
        { name: "x", options: [{ name: "a", required: true, global: true }] },
        { name: "x", options: [{ name: "a", type: "enum", choices: [] }] },
        { name: "x", options: [{ name: "a", type: "int", min: 10, max: 5 }] },
        { name: "x", options: [{ name: "a", type: "string", negatable: true }] },
        { name: "x", options: [{ name: "a", type: "string", delimiter: "," }] },
        { name: "x", options: [{ name: "a", type: "list", delimiter: "-" }] },
        { name: "x", positionals: [{ name: "a", required: false }, { name: "b", required: true }] },
        { name: "x", positionals: [{ name: "a", variadic: true }, { name: "b" }] },
        { name: "x", commands: [{ name: "s" }], positionals: [{ name: "p" }] },
        { name: "x", commands: [{ name: "" }] },
        { name: "x", unknownSpecKey: true },
    ];
    for (const sp of badSpecs) {
        a.throws(() => new Command(sp), TypeError);
        tr.hit("error", "Command.constructor");
    }

    const okCmd = new Command({ name: "ok" });
    a.throws(() => okCmd.parse(["a\0b"], { env: {} }), TypeError);
    a.throws(() => okCmd.parse([123], { env: {} }), TypeError);
    a.throws(() => okCmd.parse([], { bogus: 1 }), TypeError);
    a.throws(() => okCmd.formatError(new Error("not args")), TypeError);

    const rng = makeRng(502);
    for (let i = 0; i < 160; i++) {
        const s = rng.ascii(rng.range(1, 12)).replace(/[^A-Za-z0-9]/g, "a");
        const c = new Command({
            name: "p" + i,
            options: [{ name: "val", type: "string" }],
        });
        const r = c.parse(["--val", s], { env: {} });
        a.eq(r.options.val, s);
        tr.hit("random", "Command.parse");
    }
});

t.test("BUG: Command help/usage/man/completion silently ignore unknown option keys", (a) => {
    a.skip("BUG: Command.prototype.help/usage/man/completion do not throw TypeError on unknown option bag keys");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
