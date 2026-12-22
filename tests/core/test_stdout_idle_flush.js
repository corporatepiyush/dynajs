// covers: integration c:src/modules/libc/libc-stdout.c c:src/modules/libc/libc-event-loop.c c:src/modules/libc/libc-posix.c -- one behaviour across the loop, top-level await and posix.sleep
// Output buffered for a pipe (print, console.log, console.error) must reach the reader while the script blocks: the loop drains
// it (dyn_stdio_idle) right before it polls on a long timer or a top-level await, and posix.sleep drains it before sleeping.
// Between blocks a pipe stays block-buffered, so bursts still coalesce. Each case spawns this file as a child on a pipe, which
// writes and then blocks for 30 s; the top-level await holds a never-settling promise kept alive by a ref'd timer (no sleep as a sync point;
// posix.sleep(30000) in "print + posix.sleep" is the API under test, a justified sweep baseline row); the parent must read the bytes within 5 s, then kills the child. Not covered: a TTY stdout.
import { Spawn, args } from "dyna:sys";
import { pipeRead } from "../lib/pipes.js";
import { sleep } from "dyna:posix";
import { suite } from "../lib/kit.js";

const SELF = scriptArgs[0];
const MODES = {
    "print + timer": { out: "A-print\n", run: () => { print("A-print"); setTimeout(() => {}, 30000); } },
    "console.log + top-level await": { out: "B-log\n", run: async () => { console.log("B-log"); await new Promise(() => { setTimeout(() => {}, 30000); }); } },
    "print + posix.sleep": { out: "C-sleep\n", run: () => { print("C-sleep"); sleep(30000); } },
    "print + console.log interleaved": { out: "D1\nD2\nD3\n", run: () => { print("D1"); console.log("D2"); print("D3"); setTimeout(() => {}, 30000); } },
    "console.error on stderr + timer": { err: "E-err\n", run: () => { console.error("E-err"); setTimeout(() => {}, 30000); } },
};

if (scriptArgs[1] === "--child") {
    await MODES[scriptArgs[2]].run();
} else {
    const t = suite("test_stdout_idle_flush");
    const BIN = args()[0];
    async function readUntil(pipe, want, ms) {
        const dec = new TextDecoder();
        let got = "";
        const deadline = Date.now() + ms;
        const buf = new Uint8Array(4096);
        while (got.length < want.length && Date.now() < deadline) {
            let timer;
            const n = await Promise.race([pipeRead(pipe, buf), new Promise((r) => { timer = setTimeout(() => r(-1), deadline - Date.now()); })]);
            clearTimeout(timer);
            if (n <= 0) break;
            got += dec.decode(buf.subarray(0, n));
        }
        return got;
    }
    for (const [mode, m] of Object.entries(MODES)) {
        t.test(mode, async (a) => {
            const p = new Spawn(BIN, [SELF, "--child", mode], { stdin: "ignore" });
            try {
                const got = await readUntil(m.err ? p.stderr : p.stdout, m.err || m.out, 5000);
                a.eq(got, m.err || m.out, "bytes on the pipe while the child is blocked");
                a.eq(p.exited, false, "child is still blocked, so the bytes did not come from exit");
            } finally {
                p.close();
            }
        }, { timeoutMs: 15000 });
    }
    await t.run();
}
