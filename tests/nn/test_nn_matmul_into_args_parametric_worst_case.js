// covers: dyna:nn.matmulInto
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nn";

const F = (n) => Float32Array.from({ length: n }, (_, i) => ((i % 9) - 4) / 4);
const T = (shape) => M.Tensor.from(F(shape.reduce((a, b) => a * b, 1)), shape, "f32");

await hostile(suite("nn-matmul-into-args-worst-case"), M.matmulInto, () => [T([3, 2]), T([3, 4]), T([2, 4])]);
