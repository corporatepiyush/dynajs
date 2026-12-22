// covers: dyna:ml.LinearRegression
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);
const Y = () => Float64Array.from({ length: 8 }, (_, i) => (i * 3) % 5);

// a fresh estimator per call, so one bad fit cannot shape the next
const run = async (...args) => { const m = new M.LinearRegression(); try { await m.fit(...args); await m.predict(X(), 8, 3); } finally { m.close(); } };
await hostile(suite("ml-linear-regression-args-worst-case"), run, () => [X(), Y(), 8, 3]);
