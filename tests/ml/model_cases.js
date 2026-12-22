// A trained model is bytes: damage the serialized form every way, load it and ask it to predict.
import { damaged } from "../lib/damage.js";

const X = () => Float64Array.from({ length: 24 }, (_, i) => ((i * 7) % 11) / 3);
const y = () => Float64Array.from({ length: 8 }, (_, i) => i % 2);

export async function modelDamage(t, Model, ctor, { target = true, use = "predict" } = {}) {
    const m = new Model(...ctor);
    let bytes;
    try {
        await (target ? m.fit(X(), y(), 8, 3) : m.fit(X(), 8, 3));
        bytes = m.serialize();
    } finally { m.close(); }
    await damaged(t, async (u) => {
        const loaded = Model.deserialize(u);
        try { if (use) await loaded[use](X(), 8, 3); } finally { loaded.close(); }
    }, bytes, { name: Model.name });
}
