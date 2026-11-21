// covers: dyna:sys.unsetEnv
// unsetEnv replaces std.unsetenv. Oracle: getEnv/env() here and /usr/bin/env in a child that inherits this environment.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_sys_unset_env");
import { Exec, unsetEnv, setEnv, getEnv, env } from "dyna:sys";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }

__kitS.section("removes from this process and from children", () => {
    setEnv("DYN_UNSET_A", "1");
    setEnv("DYN_UNSET_AB", "2");
    ok(getEnv("DYN_UNSET_A") === "1", "precondition");
    ok(unsetEnv("DYN_UNSET_A") === undefined, "returns undefined");
    ok(getEnv("DYN_UNSET_A") === undefined && !("DYN_UNSET_A" in env()), "gone from getEnv and env()");
    ok(getEnv("DYN_UNSET_AB") === "2", "a longer name sharing the prefix is kept");
    const kid = String(Exec("/usr/bin/env", [], { extendEnv: true }).stdout);
    ok(!/^DYN_UNSET_A=/m.test(kid) && /^DYN_UNSET_AB=2$/m.test(kid), "a child inherits the removal");
    unsetEnv("DYN_UNSET_A");
    ok(true, "unsetting an absent name is not an error");
    unsetEnv("DYN_UNSET_AB");
});

__kitS.section("name validation", () => {
    for (const nm of ["", "A=B", "=", "A\0B", "\0"]) {
        const e = thrown(() => unsetEnv(nm));
        ok(e instanceof TypeError, "unsetEnv(" + JSON.stringify(nm) + ") is a TypeError: " + e);
    }
    setEnv("DYN_UNSET_K", "v");
    let calls = 0;
    unsetEnv({ toString() { calls++; return "DYN_UNSET_K"; } });
    ok(calls === 1 && getEnv("DYN_UNSET_K") === undefined, "toString runs once and its result is the name");
    const e = thrown(() => unsetEnv({ toString() { throw new SyntaxError("x"); } }));
    ok(e instanceof SyntaxError, "a throwing toString propagates");
    ok(thrown(() => unsetEnv(Symbol())) instanceof TypeError, "a Symbol is a TypeError");
    const long = "DYN_" + "X".repeat(100000);
    setEnv(long, "1");
    unsetEnv(long);
    ok(getEnv(long) === undefined, "a 100 KB name round-trips");
});

print("test_sys_unset_env: " + n + " checks, " + bad + " failures");
__kitS.end();
