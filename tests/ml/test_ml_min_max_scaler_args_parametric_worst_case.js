// covers: dyna:ml.MinMaxScaler
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);

// a fresh estimator per call, so one bad fit cannot shape the next
const run = async (...args) => { const m = new M.MinMaxScaler(); try { await m.fit(...args); await m.transform(X(), 8, 3); } finally { m.close(); } };
await hostile(suite("ml-min-max-scaler-args-worst-case"), run, () => [X(), 8, 3]);
