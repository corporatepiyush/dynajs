// A task board in the terminal: layout for the panes, grid for drawing and minimal repaint, keys for input.
// apps:needs dyna:term
//
// WHAT IT IS
//   A complete small TUI in one file. State is a plain object, `update(state, event)` handles one decoded key,
//   `draw(state, g)` paints a frame into a cell grid, and Screen.render sends only the cells that changed.
//
// MODULES  dyna:term (tty, keys, grid, layout) · dyna:posix (isatty)
//
// RUN      dynajs examples/terminal/tui.js        interactive in a terminal: up/down or j/k, space, a, d, q
//          dynajs examples/terminal/tui.js </dev/null     scripted: replays keys against a terminal model and checks it

import { tty, keys, grid, layout } from "dyna:term";
import * as posix from "dyna:posix";

const create = () => ({
    tasks: [{ text: "write the parser", done: true }, { text: "fuzz the parser", done: false }, { text: "ship it", done: false }],
    cursor: 0,
    input: null,
    quit: false,
});

function update(state, ev) {
    if (ev.type !== "key" || ev.action === "release") return state;
    const { key } = ev, ctrl = (ev.mods & keys.Mod.ctrl) !== 0;
    if (ctrl && key === "c") state.quit = true;
    else if (state.input !== null) {
        if (key === "escape") state.input = null;
        else if (key === "enter") {
            if (state.input.trim()) state.cursor = state.tasks.push({ text: state.input.trim(), done: false }) - 1;
            state.input = null;
        } else if (key === "backspace") state.input = Array.from(state.input).slice(0, -1).join("");
        else if (ev.text && !ctrl && state.input.length < 200) state.input += ev.text;
    } else if (key === "q") state.quit = true;
    else if (key === "down" || key === "j") state.cursor = Math.min(state.cursor + 1, state.tasks.length - 1);
    else if (key === "up" || key === "k") state.cursor = Math.max(state.cursor - 1, 0);
    else if (key === " " && state.tasks.length) state.tasks[state.cursor].done = !state.tasks[state.cursor].done;
    else if (key === "a") state.input = "";
    else if (key === "d" && state.tasks.length) {
        state.tasks.splice(state.cursor, 1);
        state.cursor = Math.max(0, Math.min(state.cursor, state.tasks.length - 1));
    }
    return state;
}

const rect = ({ x, y, width, height }) => ({ x, y, width, height });
const bold = { bold: true }, bar = { inverse: true }, faint = { dim: true };

function box(g, r, title) {
    if (r.width < 2 || r.height < 2) return;
    const line = "─".repeat(r.width - 2);
    g.put(r.x, r.y, "┌" + line + "┐");
    for (let y = r.y + 1; y < r.y + r.height - 1; y++) {
        g.put(r.x, y, "│");
        g.put(r.x + r.width - 1, y, "│");
    }
    g.put(r.x, r.y + r.height - 1, "└" + line + "┘");
    g.put(r.x + 2, r.y, " " + title + " ", bold, { clip: { x: r.x + 1, y: r.y, width: r.width - 2, height: 1 } });
}

function draw(state, g) {
    g.clear();
    const root = layout.solve({
        direction: "column",
        children: [
            { height: { fixed: 1 } },
            { direction: "row", children: [{ border: true }, { width: { percent: 35 }, border: true }] },
            { height: { fixed: 1 } },
        ],
    }, { width: g.width, height: g.height });
    const [head, body, foot] = root.children;
    const [list, detail] = body.children;
    const done = state.tasks.filter((t) => t.done).length;
    g.fill(rect(head), " ", bar);
    g.put(head.x + 1, head.y, `Tasks  ${done}/${state.tasks.length} done`, bar);

    box(g, list, "list");
    const view = list.inner;
    const first = Math.max(0, state.cursor - view.height + 1);
    state.tasks.slice(first, first + view.height).forEach((task, i) => {
        const style = first + i === state.cursor ? bar : task.done ? faint : null;
        g.put(view.x, view.y + i, `${task.done ? "[x]" : "[ ]"} ${task.text}`, style, { clip: view });
    });

    box(g, detail, "detail");
    const task = state.tasks[state.cursor];
    if (task) {
        g.put(detail.inner.x, detail.inner.y, task.text, bold, { clip: detail.inner });
        g.put(detail.inner.x, detail.inner.y + 1, task.done ? "finished" : "open", faint, { clip: detail.inner });
    }
    g.fill(rect(foot), " ", faint);
    g.put(foot.x, foot.y, state.input === null ? "space toggle  a add  d delete  q quit" : `new task: ${state.input}_`, faint, { clip: rect(foot) });
}

async function interactive() {
    const state = create();
    const term = tty.open();
    try {
        term.raw();
        await term.enter(["alt", "hideCursor"]);
        const size = () => [term.cols || 80, term.rows || 24];
        let g = new grid.Grid(...size());
        const screen = new grid.Screen(...size());
        const paint = () => (draw(state, g), term.write(screen.render(g)));
        await paint();
        while (!state.quit) {
            const { value: ev, done } = await term.next();
            if (done) break;
            if (ev.type === "resize") {
                g.close();
                g = new grid.Grid(...size());
                screen.resize(...size());
            }
            update(state, ev);
            await paint();
        }
        await term.leave();
    } finally {
        term.close();
    }
}

function scripted() {
    const state = create();
    const cols = 60, rows = 12;
    const g = new grid.Grid(cols, rows), screen = new grid.Screen(cols, rows), shown = new grid.VtModel(cols, rows);
    const text = () => Array.from({ length: rows }, (_, y) => shown.grid().rowText(y)).join("\n");
    const press = (bytes) => {
        for (const ev of keys.parse(bytes)) update(state, ev);
        draw(state, g);
        const frame = screen.render(g);
        shown.feed(frame);
        const model = shown.grid();
        for (let y = 0; y < rows; y++) if (model.rowText(y) !== g.rowText(y)) throw new Error(`row ${y} on the terminal is not the row drawn`);
        return frame.length;
    };
    const expect = (what) => {
        if (!text().includes(what)) throw new Error(`not on screen: ${what}\n${text()}`);
    };

    const full = press("");
    expect("Tasks  1/3 done");
    expect("[x] write the parser");
    const move = press("\x1b[B ");
    expect("Tasks  2/3 done");
    expect("[x] fuzz the parser");
    if (!(move < full)) throw new Error(`a two-key change repainted ${move} of ${full} bytes`);
    press("arev\x7fiew 世界\r");
    expect("[ ] reiew 世界");
    expect("Tasks  2/4 done");
    press("a\x1b");
    press("kkkkd");
    expect("Tasks  1/3 done");
    press("q");
    if (!state.quit) throw new Error("q did not quit");
    print(text());
    print("tui: ok");
}

if (posix.isatty(0) && posix.isatty(1)) await interactive();
else scripted();
