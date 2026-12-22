// How one saved iterator call is made: helpers return iterators, so the result is drained to compare it
const out = (v) => (v instanceof Set ? [...v] : v instanceof Map ? [...v] : v !== null && typeof v === "object" && typeof v.next === "function" ? v.toArray() : v);
export const call = (name, r, a) => {
    try { return out(name.startsWith("Iterator.") ? Iterator[name.slice(9)](...a) : r.values()[name](...a)); } catch (e) { if (name.startsWith("Iterator.zip")) return e.constructor.name; throw e; }
};
