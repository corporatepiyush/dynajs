// covers: contract dyna:args.* -- function-level spec for CLI arg parsing, subcommands, help, and completions
import { describeModule, verify } from "dyna:test";
import { Command, ArgsError, EXIT_OK, EXIT_USAGE } from "dyna:args";

const m = describeModule("dyna:args");

m.fn("constants", (t) => {
    t.it("exports EXIT_OK and EXIT_USAGE with exact exit status values", (a) => {
        a.expect(EXIT_OK).toBe(0);
        a.expect(EXIT_USAGE).toBe(2);
    });
});

m.cls("ArgsError", (c) => {
    c.fn("properties", (t) => {
        t.it("is an Error subclass with code, exitCode, command, subject, and suggestions", (a) => {
            const cmd = new Command({
                name: "tool",
                options: [
                    { name: "verbose", short: "v", type: "bool" },
                    { name: "version-info", type: "bool" },
                ],
            });
            let caught = null;
            try {
                cmd.parse(["--verbos"]);
            } catch (e) {
                caught = e;
            }
            a.expect(caught).toBeInstanceOf(Error);
            a.expect(caught).toBeInstanceOf(ArgsError);
            a.expect(caught.code).toBe("unknown-option");
            a.expect(caught.exitCode).toBe(EXIT_USAGE);
            a.expect(caught.command).toEqual([]);
            a.expect(caught.subject).toBe("--verbos");
            a.expect(Array.isArray(caught.suggestions)).toBe(true);
            a.expect(caught.suggestions).toContain("--verbose");
            a.expect(caught.message).toContain("did you mean");
        });

        t.it("escapes control bytes in subject as \\xNN", (a) => {
            const cmd = new Command({ name: "tool" });
            let caught = null;
            try {
                cmd.parse(["--bad\x07opt"]);
            } catch (e) {
                caught = e;
            }
            a.expect(caught).toBeInstanceOf(ArgsError);
            a.expect(caught.code).toBe("unknown-option");
            a.expect(caught.subject).toContain("\\x07");
        });

        t.it("produces all 16 documented ArgsError codes", (a) => {
            const expectCode = (cmd, argv, code, opts) => {
                let err = null;
                try {
                    cmd.parse(argv, opts);
                } catch (e) {
                    err = e;
                }
                a.expect(err).toBeInstanceOf(ArgsError);
                a.expect(err.code).toBe(code);
                a.expect(err.exitCode).toBe(2);
                return err;
            };

            const base = new Command({
                name: "cli",
                options: [
                    { name: "alpha", short: "a", type: "string" },
                    { name: "alphanumeric", type: "string" },
                    { name: "cnt", short: "c", type: "count" },
                    { name: "num", short: "n", type: "int", min: 1, max: 10 },
                    { name: "color", type: "enum", choices: ["red", "green", "blue"] },
                    { name: "once", type: "string", repeat: "error" },
                    { name: "must", type: "string", required: true },
                    { name: "lhs", type: "bool", conflicts: ["rhs"] },
                    { name: "rhs", type: "bool" },
                    { name: "cert", type: "string", requires: ["key"] },
                    { name: "key", type: "string" },
                    { name: "mode-a", type: "bool" },
                    { name: "mode-b", type: "bool" },
                ],
                groups: [{ options: ["mode-a", "mode-b"], required: true, exclusive: true }],
                positionals: [{ name: "file", required: true }],
            });

            expectCode(base, ["--nope", "--must=x", "--mode-a", "f"], "unknown-option");
            expectCode(base, ["--alp=1", "--must=x", "--mode-a", "f"], "ambiguous-option", { abbrev: true });
            expectCode(base, ["--alpha"], "missing-value");
            expectCode(base, ["--cnt=1", "--must=x", "--mode-a", "f"], "unexpected-value");
            expectCode(base, ["--num=abc", "--must=x", "--mode-a", "f"], "invalid-value");
            expectCode(base, ["--num=99", "--must=x", "--mode-a", "f"], "out-of-range");
            expectCode(base, ["--color=reed", "--must=x", "--mode-a", "f"], "invalid-choice");
            expectCode(base, ["--once=1", "--once=2", "--must=x", "--mode-a", "f"], "repeated");
            expectCode(base, ["--mode-a", "f"], "missing-option");
            expectCode(base, ["--must=x", "--mode-a"], "missing-argument");
            expectCode(base, ["--must=x", "--mode-a", "f1", "f2"], "unexpected-argument");
            expectCode(base, ["--lhs", "--rhs", "--must=x", "--mode-a", "f"], "conflict");
            expectCode(base, ["--cert=c.pem", "--must=x", "--mode-a", "f"], "requires");
            expectCode(base, ["--must=x", "f"], "group");
            expectCode(base, ["--must=x", "--mode-a", "--mode-b", "f"], "group");

            const sub = new Command({
                name: "gitlike",
                commands: [
                    { name: "commit", description: "Record changes" },
                    { name: "checkout", description: "Switch branches" },
                ],
            });
            const errUnknownCmd = expectCode(sub, ["comit"], "unknown-command");
            a.expect(errUnknownCmd.suggestions).toContain("commit");
            expectCode(sub, [], "missing-command");
        });
    });
});

m.cls("Command", (c) => {
    c.fn("constructor", (t) => {
        t.it("exposes readonly name and version properties", (a) => {
            const cmd1 = new Command({ name: "mycli", version: "1.2.3" });
            a.expect(cmd1.name).toBe("mycli");
            a.expect(cmd1.version).toBe("1.2.3");

            const cmd2 = new Command({ name: "noversion" });
            a.expect(cmd2.name).toBe("noversion");
            a.expect(cmd2.version).toBeUndefined();

            const anon = new Command({ name: "", options: [{ name: "flag", type: "bool" }] });
            a.expect(anon.name).toBe("");
            a.expect(anon.help()).toContain("program");
            a.expect(() => anon.parse(["--no-flag"])).toThrow(ArgsError);
        });

        t.it("rejects invalid CommandSpec, OptionSpec, PositionalSpec, and GroupSpec", (a) => {
            const badSpecs = [
                null,
                undefined,
                42,
                "str",
                {},
                { name: "-bad" },
                { name: "ok", bogusKey: 1 },
                { name: "ok", options: [{ name: "x", bogusOpt: 1 }] },
                { name: "ok", options: [{ name: "a" }, { name: "a" }] },
                { name: "ok", options: [{ name: "a", short: "x" }, { name: "b", short: "x" }] },
                { name: "ok", options: [{ name: "a", short: "ab" }] },
                { name: "ok", options: [{ name: "a", type: "string", required: true, default: "x" }] },
                { name: "ok", options: [{ name: "a", type: "string", required: true, global: true }] },
                { name: "ok", options: [{ name: "a", type: "enum" }] },
                { name: "ok", options: [{ name: "a", type: "enum", choices: [] }] },
                { name: "ok", options: [{ name: "a", type: "int", min: 10, max: 5 }] },
                { name: "ok", options: [{ name: "a", type: "list", delimiter: "-" }] },
                { name: "ok", options: [{ name: "a", type: "list", delimiter: "ab" }] },
                { name: "ok", options: [{ name: "a", type: "string", env: "1BAD" }] },
                { name: "ok", commands: [{ name: "sub" }], positionals: [{ name: "p" }] },
                { name: "ok", positionals: [{ name: "opt" }, { name: "req", required: true }] },
                { name: "ok", positionals: [{ name: "v", variadic: true }, { name: "after" }] },
                { name: "ok", groups: [{ options: ["nonexistent"], required: true }] },
            ];
            verify.rejectsAll(a, (spec) => new Command(spec), badSpecs);
        });

        t.it("handles hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Command(x));
            verify.prototypeIntegrity(a, () => {
                new Command({
                    name: "proto-test",
                    version: "0.1.0",
                    options: [{ name: "flag", short: "f", type: "bool" }],
                });
            });
        });
    });

    c.fn("parse", (t) => {
        t.it("parses all 8 ArgTypes: string, int, float, bool, enum, count, list, path", (a) => {
            const cmd = new Command({
                name: "types",
                options: [
                    { name: "str", short: "s", type: "string" },
                    { name: "num", short: "n", type: "int", min: -100, max: 100 },
                    { name: "ratio", short: "r", type: "float", min: 0.0, max: 1.5 },
                    { name: "flag", short: "f", type: "bool", negatable: true },
                    { name: "strict-flag", type: "bool", negatable: false },
                    { name: "level", type: "enum", choices: ["low", "med", "high"] },
                    { name: "verbose", short: "v", type: "count" },
                    { name: "tags", short: "t", type: "list", item: "string", delimiter: "," },
                    { name: "nums", type: "list", item: "int" },
                    { name: "out", short: "o", type: "path" },
                ],
            });

            const r = cmd.parse([
                "-shello",
                "-n", "-42",
                "--ratio=0.75",
                "-fvvv",
                "--strict-flag",
                "--level=high",
                "-t", "a,b",
                "--tags=c",
                "--nums=1",
                "--nums", "2",
                "-o", "/tmp/out.txt",
            ]);

            a.expect(r.action).toBe("run");
            a.expect(r.command).toEqual([]);
            a.expect(r.dashdash).toBe(-1);
            a.expect(r.unknown).toEqual([]);
            a.expect(r.options).toEqual({
                str: "hello",
                num: -42,
                ratio: 0.75,
                flag: true,
                "strict-flag": true,
                level: "high",
                verbose: 3,
                tags: ["a", "b", "c"],
                nums: [1, 2],
                out: "/tmp/out.txt",
            });
            a.expect(r.sources.str).toBe("cli");
            a.expect(r.sources.verbose).toBe("cli");

            const rNeg = cmd.parse(["--no-flag"]);
            a.expect(rNeg.options.flag).toBe(false);
            a.expect(rNeg.sources.flag).toBe("cli");

            const rFalseForms = ["false", "no", "off", "0"];
            for (const val of rFalseForms) {
                const rf = cmd.parse(["--flag=" + val]);
                a.expect(rf.options.flag).toBe(false);
            }
            const rTrueForms = ["true", "yes", "on", "1"];
            for (const val of rTrueForms) {
                const rt = cmd.parse(["--flag=" + val]);
                a.expect(rt.options.flag).toBe(true);
            }

            a.throws(() => cmd.parse(["--no-strict-flag"]), ArgsError);
            a.throws(() => cmd.parse(["--ratio=NaN"]), ArgsError);
            a.throws(() => cmd.parse(["--ratio=Infinity"]), ArgsError);
            a.throws(() => cmd.parse(["--ratio=0x10"]), ArgsError);
            a.throws(() => cmd.parse(["--num=1.5"]), ArgsError);
            a.throws(() => cmd.parse(["--num=0x10"]), ArgsError);
        });

        t.it("supports aliases, implicit values, repeat last, and short clustering", (a) => {
            const cmd = new Command({
                name: "opt-features",
                options: [
                    { name: "color", short: "c", aliases: ["colour"], type: "string", implicit: "auto" },
                    { name: "alpha", short: "a", type: "bool" },
                    { name: "beta", short: "b", type: "bool" },
                    { name: "port", short: "p", type: "int", repeat: "last" },
                ],
            });

            const r1 = cmd.parse(["-ab", "--colour", "-p80", "-p", "443"]);
            a.expect(r1.options.alpha).toBe(true);
            a.expect(r1.options.beta).toBe(true);
            a.expect(r1.options.color).toBe("auto");
            a.expect(r1.options.port).toBe(443);

            const r2 = cmd.parse(["--color=always"]);
            a.expect(r2.options.color).toBe("always");
        });

        t.it("enforces source precedence: cli > env > config > default", (a) => {
            const cmd = new Command({
                name: "prec",
                options: [
                    { name: "host", type: "string", env: "APP_HOST", default: "localhost" },
                    { name: "port", type: "int", env: "APP_PORT", default: 8080 },
                    { name: "secret", type: "string", env: "APP_SECRET", config: false, default: "none" },
                    { name: "mode", type: "string", env: "APP_MODE", default: "dev" },
                ],
            });

            const rDefault = cmd.parse([], { env: { APP_HOST: "" }, config: {} });
            a.expect(rDefault.options.host).toBe("localhost");
            a.expect(rDefault.sources.host).toBe("default");

            const rConfig = cmd.parse([], {
                env: {},
                config: { host: "cfg.local", port: 9000, secret: "should-ignore" },
            });
            a.expect(rConfig.options.host).toBe("cfg.local");
            a.expect(rConfig.sources.host).toBe("config");
            a.expect(rConfig.options.port).toBe(9000);
            a.expect(rConfig.sources.port).toBe("config");
            a.expect(rConfig.options.secret).toBe("none");
            a.expect(rConfig.sources.secret).toBe("default");

            const rEnv = cmd.parse([], {
                env: { APP_HOST: "env.local", APP_PORT: "7000" },
                config: { host: "cfg.local", port: 9000 },
            });
            a.expect(rEnv.options.host).toBe("env.local");
            a.expect(rEnv.sources.host).toBe("env");
            a.expect(rEnv.options.port).toBe(7000);
            a.expect(rEnv.sources.port).toBe("env");

            const rCli = cmd.parse(["--host=cli.local"], {
                env: { APP_HOST: "env.local" },
                config: { host: "cfg.local" },
            });
            a.expect(rCli.options.host).toBe("cli.local");
            a.expect(rCli.sources.host).toBe("cli");
        });

        t.it("parses typed positionals, defaults, variadics, -- separator, and posix mode", (a) => {
            const cmd = new Command({
                name: "pos",
                options: [{ name: "flag", short: "f", type: "bool" }],
                positionals: [
                    { name: "count", type: "int", min: 1, max: 100, required: true },
                    { name: "kind", type: "enum", choices: ["a", "b"], default: "a" },
                    { name: "rest", type: "string", variadic: true },
                ],
            });

            const r1 = cmd.parse(["5", "b", "x", "y"]);
            a.expect(r1.positionals).toEqual({ count: 5, kind: "b", rest: ["x", "y"] });
            a.expect(r1.dashdash).toBe(-1);

            const r2 = cmd.parse(["10"]);
            a.expect(r2.positionals).toEqual({ count: 10, kind: "a" });

            const rDash = cmd.parse(["7", "b", "--", "--flag", "-x"]);
            a.expect(rDash.options.flag).toBe(false);
            a.expect(rDash.dashdash).toBe(2);
            a.expect(rDash.positionals).toEqual({ count: 7, kind: "b", rest: ["--flag", "-x"] });

            const rPosix = cmd.parse(["3", "b", "--flag"], { posix: true });
            a.expect(rPosix.options.flag).toBe(false);
            a.expect(rPosix.positionals).toEqual({ count: 3, kind: "b", rest: ["--flag"] });

            const cmdPosix = new Command({
                name: "pos-spec",
                posix: true,
                options: [{ name: "flag", short: "f", type: "bool" }],
                positionals: [{ name: "args", variadic: true }],
            });
            const rSpecPosix = cmdPosix.parse(["first", "--flag"]);
            a.expect(rSpecPosix.options.flag).toBe(false);
            a.expect(rSpecPosix.positionals.args).toEqual(["first", "--flag"]);
        });

        t.it("parses nested subcommands, aliases, global options, nested config, and commandRequired", (a) => {
            const cmd = new Command({
                name: "app",
                version: "2.0.0",
                options: [
                    { name: "verbose", short: "v", type: "count", global: true },
                    { name: "root-only", type: "bool" },
                ],
                commands: [
                    {
                        name: "db",
                        aliases: ["database"],
                        heading: "Storage",
                        commands: [
                            {
                                name: "migrate",
                                options: [
                                    { name: "dry-run", type: "bool" },
                                    { name: "steps", type: "int", default: 1 },
                                ],
                                positionals: [{ name: "target", default: "head" }],
                            },
                        ],
                    },
                    {
                        name: "secret-cmd",
                        hidden: true,
                    },
                ],
            });

            const r = cmd.parse(["-v", "database", "migrate", "--dry-run", "-v"], {
                config: { db: { migrate: { steps: 5 } } },
            });
            a.expect(r.action).toBe("run");
            a.expect(r.command).toEqual(["db", "migrate"]);
            a.expect(r.options.verbose).toBe(2);
            a.expect(r.options["dry-run"]).toBe(true);
            a.expect(r.options.steps).toBe(5);
            a.expect(r.sources.steps).toBe("config");
            a.expect(r.positionals.target).toBe("head");

            const rHidden = cmd.parse(["secret-cmd"]);
            a.expect(rHidden.command).toEqual(["secret-cmd"]);

            const rHelpFlag = cmd.parse(["db", "migrate", "--help"]);
            a.expect(rHelpFlag.action).toBe("help");
            a.expect(rHelpFlag.command).toEqual(["db", "migrate"]);
            a.expect(rHelpFlag.options).toEqual({});
            a.expect(rHelpFlag.positionals).toEqual({});

            const rHelpSub = cmd.parse(["help", "db", "migrate"]);
            a.expect(rHelpSub.action).toBe("help");
            a.expect(rHelpSub.command).toEqual(["db", "migrate"]);

            const rVer = cmd.parse(["-V"]);
            a.expect(rVer.action).toBe("version");
            a.expect(rVer.command).toEqual([]);

            const optSub = new Command({
                name: "opt-sub",
                commandRequired: false,
                help: false,
                commands: [{ name: "sub" }],
            });
            const rNoSub = optSub.parse([]);
            a.expect(rNoSub.action).toBe("run");
            a.expect(rNoSub.command).toEqual([]);
            a.throws(() => optSub.parse(["--help"]), ArgsError);
        });

        t.it("collects unknown options when allowUnknown is true and supports abbrev", (a) => {
            const cmd = new Command({
                name: "unk",
                allowUnknown: true,
                options: [
                    { name: "format", type: "string" },
                    { name: "force", type: "bool" },
                ],
                positionals: [{ name: "files", variadic: true }],
            });

            const r = cmd.parse(["--extra=1", "-z", "--format=json", "a.txt"]);
            a.expect(r.options.format).toBe("json");
            a.expect(r.unknown).toEqual(["--extra=1", "-z"]);
            a.expect(r.positionals.files).toEqual(["a.txt"]);

            const rAbbrev = cmd.parse(["--form=yaml"], { abbrev: true });
            a.expect(rAbbrev.options.format).toBe("yaml");
        });

        t.it("rejects NUL bytes in argv, bad ParseOptions keys, and hostile arguments", (a) => {
            const cmd = new Command({
                name: "strict",
                options: [{ name: "x", type: "string" }],
            });
            a.throws(() => cmd.parse(["--x=a\0b"]), TypeError);
            a.throws(() => cmd.parse([], { bogusOpt: true }), TypeError);
            a.throws(() => cmd.parse([123]), TypeError);

            verify.hostileArgs(a, (x) => cmd.parse(x));
            verify.hostileArgs(a, (x) => cmd.parse([], x));
            verify.prototypeIntegrity(a, () => {
                cmd.parse(["--x=ok"]);
            });
        });
    });

    c.fn("help", (t) => {
        t.it("renders wrapped help with headings, deprecated notices, epilog, and omits hidden items", (a) => {
            const cmd = new Command({
                name: "mytool",
                version: "1.0.0",
                description: "A test CLI tool for verifying help rendering.",
                epilog: "See https://example.com for docs.",
                options: [
                    {
                        name: "output",
                        short: "o",
                        type: "path",
                        placeholder: "FILE",
                        heading: "Output Options",
                        description: "Write results to FILE.",
                    },
                    {
                        name: "legacy",
                        type: "bool",
                        deprecated: "use --output instead",
                        description: "Old option.",
                    },
                    {
                        name: "old-bool",
                        type: "bool",
                        deprecated: true,
                    },
                    {
                        name: "secret",
                        type: "string",
                        hidden: true,
                        description: "Should not appear.",
                    },
                ],
                commands: [
                    { name: "run", description: "Run the job.", heading: "Core" },
                    { name: "internal", description: "Hidden sub.", hidden: true },
                ],
            });

            const text = cmd.help({ width: 72 });
            a.expect(text.endsWith("\n")).toBe(true);
            a.expect(text).toContain("Usage:");
            a.expect(text).toContain("Output Options");
            a.expect(text).toContain("<FILE>");
            a.expect(text).toContain("[deprecated: use --output instead]");
            a.expect(text).toContain("[deprecated");
            a.expect(text).toContain("See https://example.com for docs.");
            a.expect(text).toContain("Core");
            a.expect(text).not.toContain("secret");
            a.expect(text).not.toContain("internal");

            const subHelp = cmd.help({ command: ["run"], width: 60 });
            a.expect(subHelp).toContain("mytool run");
            a.expect(subHelp.endsWith("\n")).toBe(true);

            a.throws(() => cmd.help({ width: 0 }), RangeError);
            a.throws(() => cmd.help({ width: -5 }), RangeError);
            a.throws(() => cmd.help({ command: ["does-not-exist"] }), RangeError);

            verify.hostileArgs(a, (x) => cmd.help(x));
            verify.prototypeIntegrity(a, () => {
                cmd.help();
            });
        });
    });

    c.fn("usage", (t) => {
        t.it("returns the Usage line for root and subcommands and validates TextOptions", (a) => {
            const cmd = new Command({
                name: "ucli",
                commands: [
                    {
                        name: "copy",
                        positionals: [
                            { name: "src", required: true },
                            { name: "dst", required: true },
                        ],
                    },
                ],
            });

            const rootUsage = cmd.usage();
            a.expect(rootUsage).toStartWith("Usage:");
            a.expect(rootUsage).toContain("ucli");

            const subUsage = cmd.usage({ command: ["copy"], width: 80 });
            a.expect(subUsage).toStartWith("Usage:");
            a.expect(subUsage).toContain("copy");
            a.expect(subUsage).toContain("<src>");
            a.expect(subUsage).toContain("<dst>");

            a.throws(() => cmd.usage({ width: 0 }), RangeError);
            a.throws(() => cmd.usage({ command: ["missing"] }), RangeError);
            verify.hostileArgs(a, (x) => cmd.usage(x));
            verify.prototypeIntegrity(a, () => {
                cmd.usage();
            });
        });
    });

    c.fn("man", (t) => {
        t.it("generates deterministic roff man pages with date and non-ASCII escaping", (a) => {
            const cmd = new Command({
                name: "mantool",
                version: "3.1.4",
                description: "Café tool with résumé support.",
                options: [
                    { name: "verbose", short: "v", type: "bool", description: "Verbose output." },
                    { name: "hidden-opt", type: "bool", hidden: true },
                ],
            });

            const m1 = cmd.man({ date: "2026-01-15" });
            const m2 = cmd.man({ date: "2026-01-15" });
            a.expect(m1).toBe(m2);
            a.expect(m1).toContain(".TH");
            a.expect(m1).toContain("2026\\-01\\-15");
            a.expect(m1).toContain("\\[u00E9]");
            a.expect(m1).not.toContain("hidden-opt");

            a.throws(() => cmd.man({ date: "a".repeat(65) }), RangeError);
            a.throws(() => cmd.man({ date: "bad\x01date" }), TypeError);
            a.throws(() => cmd.man({ width: 0 }), RangeError);
            verify.hostileArgs(a, (x) => cmd.man(x));
            verify.prototypeIntegrity(a, () => {
                cmd.man();
            });
        });
    });

    c.fn("completion", (t) => {
        t.param("generates completion scripts for bash, zsh, and fish", [
            { shell: "bash", marker: "complete" },
            { shell: "zsh", marker: "#compdef" },
            { shell: "fish", marker: "complete -c" },
        ], (a, row) => {
            const cmd = new Command({
                name: "compcli",
                options: [
                    { name: "format", short: "f", type: "enum", choices: ["json", "yaml"] },
                    { name: "secret", type: "bool", hidden: true },
                ],
                commands: [
                    { name: "build", description: "Build target" },
                    { name: "hidden-sub", hidden: true },
                ],
            });

            const script = cmd.completion(row.shell);
            a.expect(script).toContain(row.marker);
            a.expect(script).toContain("compcli");
            a.expect(script).toContain("build");
            a.expect(script).toContain("json");
            a.expect(script).not.toContain("secret");
            if (row.shell === "bash") {
                a.expect(script).toContain("subs=('build' 'help')");
            }

            const renamed = cmd.completion(row.shell, { name: "custom-bin" });
            a.expect(renamed).toContain("custom-bin");
        });

        t.it("rejects invalid shell and handles hostile arguments", (a) => {
            const cmd = new Command({ name: "compcli" });
            a.throws(() => cmd.completion("powershell"));
            a.throws(() => cmd.completion("bash", { name: "bad\0name" }), TypeError);
            verify.hostileArgs(a, (x) => cmd.completion(x));
            verify.hostileArgs(a, (x) => cmd.completion("bash", x));
            verify.prototypeIntegrity(a, () => {
                cmd.completion("bash");
            });
        });
    });

    c.fn("formatError", (t) => {
        t.it("formats an ArgsError with error prefix, usage line, and --help hint", (a) => {
            const cmd = new Command({
                name: "errcli",
                options: [{ name: "port", type: "int" }],
            });
            let caught = null;
            try {
                cmd.parse(["--port=bad"]);
            } catch (e) {
                caught = e;
            }
            a.expect(caught).toBeInstanceOf(ArgsError);

            const formatted = cmd.formatError(caught, { width: 80 });
            a.expect(formatted).toContain("error:");
            a.expect(formatted).toContain("Usage:");
            a.expect(formatted).toContain("--help");

            a.throws(() => cmd.formatError(new Error("plain")), TypeError);
            a.throws(() => cmd.formatError(caught, { width: 0 }), RangeError);
            verify.hostileArgs(a, (x) => cmd.formatError(x));
            verify.prototypeIntegrity(a, () => {
                cmd.formatError(caught);
            });
        });
    });
});

m.run();
