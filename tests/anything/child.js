// Runs saved cases [from, to) of one module and reports contract violations; a crash or hang shows as the last AT line.
import { plan } from "./cases.js";
import * as sys from "dyna:sys";
import { build, makeContext } from "./values.js";
import { namespace, resolve } from "./surface.js";

const [module, from, to] = [scriptArgs[1], Number(scriptArgs[2]), Number(scriptArgs[3])];
const D = await plan(module), values = D.values;
const ns = await namespace(module);

const make = (i, ctx) => build(values[i], ctx);
for (let i = from; i < Math.min(to, D.cases.length); i++) {
    const [t, mode, self, ...args] = D.cases[i];
    const target = D.targets[t];
    console.log("AT " + i);
    try {
        const ctx = makeContext(), list = args.map((v) => make(v, ctx));
        ctx.args = list;
        const f = target.kind === "getter" ? Object.getOwnPropertyDescriptor(resolve(ns, target.path.slice(0, -1)), target.path.at(-1)).get : resolve(ns, target.path);
        let receiver;
        if (self >= 0) receiver = make(self, ctx);
        else if (target.kind === "call") receiver = resolve(ns, target.path.slice(0, -1));
        else if (target.make) receiver = new (resolve(ns, target.path.slice(0, -2)))(...target.make.map((d) => build(d, ctx)));
        else receiver = resolve(ns, target.path.slice(0, -1));
        const r = mode === 1 ? Reflect.construct(f, list) : Reflect.apply(f, receiver, list);
        if (r !== null && typeof r === "object") {
            if (typeof r.then === "function") r.then(() => {}, () => {});
            else if (typeof r.next === "function") for (let k = 0; k < 8 && !r.next().done; k++);
        }
    } catch (e) {
        if (!(e instanceof Error) && !(e instanceof DOMException)) console.log("BAD " + i + " threw a non-Error: " + String(typeof e) + " " + String(e).slice(0, 80));
    }
    if (Object.keys(Object.prototype).length || Object.keys(Array.prototype).length) console.log("BAD " + i + " polluted a built-in prototype");
}
console.log("DONE");
sys.exit(0);
