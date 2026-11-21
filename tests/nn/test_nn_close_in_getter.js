// covers: dyna:nn.Tensor
// test_nn_close_in_getter.js -- the shape getter builds its array without running Array.prototype setters that could close the tensor.
import { Tensor } from "dyna:nn";
import { suite } from "../lib/kit.js";
import { withSetter } from "../lib/inhook.js";

const t = suite("test_nn_close_in_getter");

t.test("Tensor.shape: no prototype setter runs", (a) => {
    const x = new Tensor([2, 3]);
    let hits = 0;
    const s = withSetter(Array.prototype, 0, () => { hits++; x.close(); }, () => x.shape);
    a.eq(hits, 0, "setter calls");
    a.deep(s, [2, 3]);
    x.close();
});

await t.run();
