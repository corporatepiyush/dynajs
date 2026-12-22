// An expect-style test driver: run a program on a pseudo-terminal, wait for output or screen text, send keys.
// apps:needs dyna:pty dyna:term
//
// WHAT IT IS
//   `Session` is the whole driver. It spawns a command on a pty, feeds everything the program writes into a terminal
//   model, and lets a script wait for a pattern in the raw output or on the rendered screen, with a deadline.
//   Run directly it checks itself by driving a shell and the task board (tui.js) like a person would.
//
// MODULES  dyna:pty (spawn) · dyna:term (grid.VtModel, keys.encodeKey) · dyna:sys (args)
//
// RUN      dynajs examples/terminal/expect.js

import { spawn } from "dyna:pty";
import { grid, keys } from "dyna:term";
import * as sys from "dyna:sys";

const KEEP = 1 << 16;

export class Session {
    #pty;
    #model;
    #rows;
    #decoder = new TextDecoder();
    #output = "";
    #wake = [];
    #eof = false;
    #pumping;

    static async spawn(command, { args = [], cols = 80, rows = 24, env } = {}) {
        const session = new Session();
        session.#rows = rows;
        session.#model = new grid.VtModel(cols, rows);
        session.#pty = await spawn(command, { args, cols, rows, ...(env ? { env } : {}) });
        session.#pumping = session.#pump();
        return session;
    }

    async #pump() {
        try {
            for await (const chunk of this.#pty) {
                this.#model.feed(chunk);
                this.#output = (this.#output + this.#decoder.decode(chunk, { stream: true })).slice(-KEEP);
                this.#notify();
            }
        } finally {
            this.#eof = true;
            this.#notify();
        }
    }

    #notify() {
        for (const wake of this.#wake.splice(0)) wake();
    }

    screen() {
        const g = this.#model.grid();
        const rows = Array.from({ length: this.#rows }, (_, y) => g.rowText(y).trimEnd());
        g.close();
        return rows.join("\n");
    }

    // `pattern` is a string or RegExp. Output is consumed up to the match; the screen is matched as it stands.
    async expect(pattern, { on = "output", timeoutMs = 10000 } = {}) {
        const deadline = Date.now() + timeoutMs;
        for (;;) {
            if (typeof pattern !== "string") pattern.lastIndex = 0;
            const text = on === "screen" ? this.screen() : this.#output;
            const found = typeof pattern === "string" ? (text.includes(pattern) ? [pattern] : null) : pattern.exec(text);
            if (found) {
                if (on !== "screen") this.#output = text.slice((found.index ?? text.indexOf(pattern)) + found[0].length);
                return found;
            }
            const left = deadline - Date.now();
            if (this.#eof || left <= 0)
                throw new Error(`${this.#eof ? "the program ended" : "timed out"} waiting for ${pattern}\n--- screen\n${this.screen()}\n---`);
            let timer;
            await new Promise((resolve) => {
                this.#wake.push(resolve);
                timer = setTimeout(resolve, left);
            });
            clearTimeout(timer);
        }
    }

    send(data) {
        return this.#pty.write(data);
    }

    // The program gets SIGWINCH; the model starts blank at the new size, so wait for the program to repaint.
    resize(cols, rows) {
        this.#model.close();
        this.#model = new grid.VtModel(cols, rows);
        this.#rows = rows;
        this.#pty.resize(cols, rows);
    }

    press(key, mods = 0) {
        return this.#pty.write(keys.encodeKey({ key, mods }));
    }

    // Waits for the program to end and releases the pty; a program still running after `timeoutMs` is killed.
    async close({ timeoutMs = 10000 } = {}) {
        const killer = setTimeout(() => this.#pty.kill("SIGKILL"), timeoutMs);
        const status = await this.#pty.wait();
        clearTimeout(killer);
        await this.#pumping;
        await this.#pty.close();
        this.#model.close();
        return status;
    }
}

function check(what, ok) {
    if (!ok) throw new Error(`check failed: ${what}`);
    print(`ok  ${what}`);
}

async function shell() {
    const s = await Session.spawn("sh", { env: { PS1: "ready> ", PATH: sys.getEnv("PATH") } });
    try {
        await s.expect("ready> ");
        await s.send("echo answer=$((6 * 7))\r");
        const m = await s.expect(/answer=(\d+)\r/);
        check("the shell computed 42", m[1] === "42");
        await s.send("stty size\r");
        check("the program sees the pty size", (await s.expect(/(\d+) (\d+)\r/))[0] === "24 80\r");
        // The job reports itself from the foreground: a ^C typed earlier would reach the shell, not the job.
        await s.send("sh -c 'echo job-$((1)); exec sleep 30'\r");
        await s.expect("job-1\r\n");
        await s.send("\x03");
        await s.expect("ready> ");
        check("^C interrupts the foreground job", true);
        await s.send("exit 3\r");
    } finally {
        const status = await s.close();
        check("the exit status comes back", status.code === 3);
    }
}

async function board() {
    const here = scriptArgs[0].replace(/[^/]*$/, "");
    const s = await Session.spawn(sys.args()[0], { args: [here + "tui.js"], cols: 60, rows: 12 });
    let status;
    try {
        await s.expect("Tasks  1/3 done", { on: "screen" });
        await s.press("down");
        await s.press(" ");
        await s.expect("Tasks  2/3 done", { on: "screen" });
        await s.send("adrive it\r");
        await s.expect("[ ] drive it", { on: "screen" });
        check("the task board follows the keys typed at it", true);
        await s.send("q");
    } finally {
        status = await s.close();
    }
    check("q leaves the task board with status 0", status.code === 0);
}

if (scriptArgs[0].endsWith("expect.js")) {
    await shell();
    await board();
    print("expect: ok");
}
