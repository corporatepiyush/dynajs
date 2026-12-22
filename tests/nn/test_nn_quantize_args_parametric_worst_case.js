// covers: dyna:nn.quantize
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);
const T = (shape) => M.Tensor.from(F(shape.reduce((a, b) => a * b, 1)), shape, "f32");

await hostile(suite("nn-quantize-args-worst-case"), M.quantize, () => [T([4, 32]), "q8_0"]);
