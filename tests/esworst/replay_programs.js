// Replays one family of saved programs on the engine.
import { sanScale } from "../lib/parametric.js";
import { runProgram } from "./program.js";
import * as F from "dyna:file";
import * as sys from "dyna:sys";

export async function replayPrograms(t, family) {
    // the promise programs leave rejections unhandled on purpose, which would fail the process: run it with the check off
    if (family === "promise" && !sys.getEnv("DYNA_REJECTIONS_OFF")) {
        sys.setEnv("DYNA_REJECTIONS_OFF", "1");
        const r = sys.exec(String(sys.args()[0]), ["--no-unhandled-rejection", "tests/esworst/test_es_prog_promise_parametric_worst_case.js"], { stdin: "ignore" });
        console.log(String(r.stdout).trimEnd());
        sys.exit(String(r.stdout).includes(" 0 failed") ? 0 : 1);
    }
    const list = JSON.parse(F.readFile("tests/esworst/vectors/prog_" + family + ".json", "utf8")).filter((_, i) => i % sanScale(1, 4) === 0);
    t.test(family + ": " + list.length + " generated programs behave as in the reference", async (a) => {
        let bad = 0;
        for (const c of list) {
            const got = await runProgram(c.s);
            if (got === c.e) a.ok(true);
            else if (++bad <= 8) a.ok(false, c.s.replace(/\n/g, " ") + "\n    got  " + got + "\n    want " + c.e);
        }
        a.eq(bad, 0, "programs that differ");
    });
    await t.run();
}
