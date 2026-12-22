// covers: dyna:ml.GradientBoostingClassifier
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:ml";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);
const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

// a fresh estimator per call, so one bad fit cannot shape the next
const run = async (...args) => { const m = new M.GradientBoostingClassifier({ nEstimators: 3 }); try { await m.fit(...args); await m.predict(X(), 8, 3); } finally { m.close(); } };
await hostile(suite("ml-gradient-boosting-classifier-args-worst-case"), run, () => [X(), y(), 8, 3]);
