// covers: dyna:image.iouMatrix
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-iou-matrix-args-worst-case"), M.iouMatrix, () => [new Float32Array(4), new Float32Array([0, 0, 2, 2, 1, 1, 3, 3]), new Float32Array([0, 0, 1, 1, 2, 2, 4, 4])]);
