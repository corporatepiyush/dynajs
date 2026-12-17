// A terminal inside a terminal: run a program on a pseudo-terminal, keep its screen in a model, repaint your own.
// apps:needs dyna:pty dyna:term
//
// WHAT IT IS
//   The whole loop a terminal multiplexer is built on, in about 300 lines:
//
//   child     a shell (or any command) on a pty, sized to the pane
//   screen    its output is fed to a terminal model (grid.VtModel); that model is the pane
//   queries   a VT parser watches the same bytes and answers what a real terminal must answer (cursor position,
//             status, device attributes) and picks up the window title
//   paint     the pane and a status line are composed into one frame; only changed cells are sent
//   input     your keys go to the child byte for byte; Ctrl-] quits
//   resize    the pty is resized (the child gets SIGWINCH) and the recent output is replayed at the new size
//
//   Limits of the model: no alternate screen and no scrollback, so a full-screen program leaves its last frame.
//
// MODULES  dyna:pty (spawn) · dyna:term (grid, vtparse, tty, layout) · dyna:posix (isatty)
//
// RUN      dynajs examples/terminal/pty-terminal.js [command args...]     in a terminal
//          dynajs examples/terminal/pty-terminal.js </dev/null           scripted: drives a shell and checks the screen

import { spawn } from "dyna:pty";
import { grid, vtparse, tty, layout } from "dyna:term";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

const QUIT = 0x1d; // Ctrl-]
const ESC = 0x1b;
const FINAL_N = 0x6e, FINAL_C = 0x63; // the queries answered here end in "n" or "c"
const HISTORY_MAX = 1 << 18;

class Terminal {
    #pty = null;
    #pane = null;
    #screen;
    #frame;
    #parser = new vtparse.Parser();
    #history = [];
    #historyBytes = 0;
    #sawEscape = false;
    #title = "";
    #pending = null;
    #write;

    constructor(cols, rows, write) {
        this.#write = write;
        this.#layout(cols, rows);
        this.#screen = new grid.Screen(this.cols, this.rows);
        this.onpaint = () => {};
    }

    #layout(cols, rows) {
        this.cols = Math.max(2, cols);
        this.rows = Math.max(2, rows);
        const [pane, status] = layout.solve({ direction: "column", children: [{}, { height: { fixed: 1 } }] },
            { width: this.cols, height: this.rows }).children;
        this.paneRows = pane.height;
        this.statusRow = status.y;
        this.#frame?.close();
        this.#frame = new grid.Grid(this.cols, this.rows);
        this.#pane?.close();
        this.#pane = new grid.VtModel(this.cols, this.paneRows);
    }

    async start(command, args, env) {
        this.command = command;
        this.#pty = await spawn(command, { args, cols: this.cols, rows: this.paneRows, ...(env ? { env } : {}) });
    }

    // Reads the child until it hangs up, then returns its exit status.
    async run() {
        for await (const chunk of this.#pty) {
            this.#remember(chunk);
            const replies = this.#receive(chunk);
            if (replies) this.#pty.write(replies).catch(() => {});
            this.#schedule();
        }
        this.paint();
        return this.#pty.wait();
    }

    #remember(chunk) {
        this.#history.push(chunk.slice());
        this.#historyBytes += chunk.length;
        while (this.#historyBytes > HISTORY_MAX && this.#history.length > 1) this.#historyBytes -= this.#history.shift().length;
    }

    // A reply must carry the cursor position at the point of the query, so the chunk is applied up to each query end.
    #receive(chunk) {
        let replies = "", from = 0;
        const escape = chunk.includes(ESC);
        if (escape || this.#sawEscape) {
            for (let i = 0; i < chunk.length; i++) {
                if (chunk[i] !== FINAL_N && chunk[i] !== FINAL_C) continue;
                replies += this.#apply(chunk.subarray(from, i + 1));
                from = i + 1;
            }
        }
        replies += this.#apply(chunk.subarray(from));
        this.#sawEscape = chunk.subarray(-8).includes(ESC);
        return replies;
    }

    #apply(bytes) {
        if (!bytes.length) return "";
        this.#pane.feed(bytes);
        let replies = "";
        for (const ev of this.#parser.feed(bytes)) {
            if (ev.type === "osc" && (ev.code === 0 || ev.code === 2)) this.#title = ev.data;
            if (ev.type !== "csi" || ev.private !== "" || ev.intermediates !== "") continue;
            const first = ev.params[0]?.[0] ?? -1;
            if (ev.final === "n" && first === 6) {
                const { x, y } = this.#pane.cursor;
                replies += `\x1b[${y + 1};${x + 1}R`;
            } else if (ev.final === "n" && first === 5) replies += "\x1b[0n";
            else if (ev.final === "c" && first <= 0) replies += "\x1b[?1;2c";
        }
        return replies;
    }

    #schedule() {
        this.#pending ??= setTimeout(() => this.paint(), 8);
    }

    paint() {
        clearTimeout(this.#pending);
        this.#pending = null;
        const frame = this.#frame, pane = this.#pane.grid();
        frame.clear();
        frame.composite([{ grid: pane, x: 0, y: 0, opaque: true }]);
        pane.close();
        const bar = { inverse: true };
        frame.fill({ x: 0, y: this.statusRow, width: this.cols, height: 1 }, " ", bar);
        frame.put(0, this.statusRow, ` ${this.#title || this.command}  ${this.cols}x${this.paneRows}  ^] quits`, bar);
        const { x, y, visible } = this.#pane.cursor;
        const bytes = this.#screen.render(frame, { cursor: visible ? { x, y } : "hide" });
        if (bytes) this.#write(bytes);
        this.onpaint();
    }

    // Keys from the user. Returns false when they asked to quit.
    async input(bytes) {
        const stop = bytes.indexOf(QUIT);
        const send = stop < 0 ? bytes : bytes.subarray(0, stop);
        if (send.length) await this.#pty.write(send);
        return stop < 0;
    }

    resize(cols, rows) {
        this.#layout(cols, rows);
        this.#screen.resize(this.cols, this.rows);
        for (const chunk of this.#history) this.#pane.feed(chunk);
        this.#pty.resize(this.cols, this.paneRows);
        this.paint();
    }

    paneRow(y) {
        const pane = this.#pane.grid();
        const text = pane.rowText(y);
        pane.close();
        return text;
    }

    async close() {
        clearTimeout(this.#pending);
        await this.#pty?.close();
        this.#parser.close();
        this.#pane.close();
        this.#frame.close();
        this.#screen.close();
    }
}

async function interactive(command, args) {
    const host = tty.open();
    let status = { code: 0, signal: null };
    const size = () => [host.cols || 80, host.rows || 24];
    const term = new Terminal(...size(), (bytes) => host.write(bytes).catch(() => {}));
    let watch;
    try {
        await term.start(command, args);
        host.raw();
        await host.enter(["alt"]);
        let [cols, rows] = size();
        watch = setInterval(() => {
            const [c, r] = size();
            if (c !== cols || r !== rows) term.resize(cols = c, rows = r);
        }, 100);
        const child = term.run().then((s) => { status = s; });
        const user = (async () => {
            const buf = new Uint8Array(4096);
            for (;;) {
                const n = await host.read(buf);
                if (n === 0 || !(await term.input(buf.slice(0, n)))) return;
            }
        })();
        await Promise.race([child, user]);
    } finally {
        clearInterval(watch);
        await term.close();
        await host.leave().catch(() => {});
        host.close();
    }
    return status.code ?? 1;
}

async function scripted() {
    let cols = 60, rows = 12;
    let user = new grid.VtModel(cols, rows);
    const row = (y) => {
        const g = user.grid();
        const text = g.rowText(y);
        g.close();
        return text;
    };
    const screen = () => Array.from({ length: rows }, (_, y) => row(y)).join("\n");
    const term = new Terminal(cols, rows, (bytes) => user.feed(bytes));
    await term.start("sh", [], { PS1: "$ ", PATH: sys.getEnv("PATH") });
    let painted = () => {};
    term.onpaint = () => painted();
    const child = term.run();
    const encoder = new TextEncoder();
    const type = (text) => term.input(encoder.encode(text));
    const until = async (what, pattern) => {
        const timer = setTimeout(() => painted(), 10000);
        const deadline = Date.now() + 10000;
        while (!pattern.test(screen())) {
            if (Date.now() >= deadline) throw new Error(`timed out waiting for ${what}\n${screen()}`);
            await new Promise((resolve) => { painted = resolve; });
        }
        clearTimeout(timer);
        painted = () => {};
        print(`ok  ${what}`);
    };

    await until("the shell prompts inside the pane", /^\$ /m);
    await type("echo hello from the pane\r");
    await until("typed commands run and their output is drawn", /^hello from the pane/m);
    await type("clear 2>/dev/null; printf '\\033[2J\\033[HA\\033[6n'; stty raw -echo; dd bs=1 count=6 2>/dev/null | od -c; stty sane\r");
    await until("a cursor position query is answered", /033\s+\[\s+1\s+;\s+2\s+R/);
    await type("printf '\\033]2;build log\\007\\033[31mred\\033[0m\\n'\r");
    await until("the title reaches the status line", / build log  60x11/);
    await until("colored output is drawn", /^red/m);
    const g = user.grid();
    const y = Array.from({ length: rows }, (_, i) => i).find((i) => g.rowText(i).startsWith("red"));
    if (g.cell(0, y).style.fg !== 1) throw new Error("the color of the pane was lost");
    g.close();
    user.close();
    cols = 50;
    rows = 8;
    user = new grid.VtModel(cols, rows);
    term.resize(cols, rows);
    await until("a resize repaints at the new size", / build log  50x7/);
    await type("stty size\r");
    await until("the child sees the new size", /^7 50/m);
    if (await term.input(Uint8Array.of(QUIT))) throw new Error("Ctrl-] did not quit");
    await type("exit 0\r");
    const status = await child;
    for (let y = 0; y < term.paneRows; y++) if (row(y) !== term.paneRow(y)) throw new Error(`row ${y} differs from the pane`);
    print("ok  the screen shows exactly the pane");
    await term.close();
    user.close();
    if (status.code !== 0) throw new Error(`the shell exited with ${status.code}`);
    print("pty-terminal: ok");
}

if (posix.isatty(0) && posix.isatty(1)) {
    const [command = sys.getEnv("SHELL") || "sh", ...args] = scriptArgs.slice(1);
    sys.exit(await interactive(command, args));
} else {
    await scripted();
}
