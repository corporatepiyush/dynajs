// tests/types/globals: compile-time contract of the prototype extensions (Array transducers/applicatives, Date durations) in src/types/globals.d.ts (tsc --strict --noEmit against dynajs.d.ts); @ts-expect-error lines must stay errors.
export {};

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const doubling = <A>(next: TransformerLike<A, number>): TransformerLike<A, number> => ({
    "@@transducer/init": next["@@transducer/init"],
    "@@transducer/step": (acc, v) => next["@@transducer/step"](acc, v * 2),
    "@@transducer/result": (acc) => next["@@transducer/result"](acc),
});
const total = [1, 2, 3].transduce(doubling, (acc: number, v: number) => acc + v, 0);
assert<Eq<typeof total, number>>();
const doublingInit = <A, R>(next: InitTransformerLike<A, number, R>): InitTransformerLike<A, number, R> => ({
    "@@transducer/init": () => next["@@transducer/init"](),
    "@@transducer/step": (acc, v) => next["@@transducer/step"](acc, v * 2),
    "@@transducer/result": (acc) => next["@@transducer/result"](acc),
});
const collected = [1, 2].into([] as number[], doublingInit);
assert<Eq<typeof collected, number[]>>();
const joined = [1, 2].into("", (next: InitTransformerLike<string, string, string>): InitTransformerLike<string, number, string> => ({
    "@@transducer/init": () => next["@@transducer/init"](),
    "@@transducer/step": (acc, v) => next["@@transducer/step"](acc, String(v)) as string,
    "@@transducer/result": (acc) => acc,
}));
assert<Eq<typeof joined, string>>();
const target: InitTransformerLike<number[], number, number> = {
    "@@transducer/init": () => [],
    "@@transducer/step": (acc, v) => (acc.push(v), acc),
    "@@transducer/result": (acc) => acc.length,
};
const viaTarget = [1, 2].into(target, doublingInit);
assert<Eq<typeof viaTarget, number>>();
// @ts-expect-error into runs the transducer's init: a transformer without it throws at run time
[1, 2].into([] as number[], doubling);
// @ts-expect-error a transducer is a function over a transformer, not a bare value
[1, 2].transduce(5, (acc: number, v: number) => acc + v, 0);
// @ts-expect-error into takes a target first: array, string, object or transformer
[1, 2].into(5, doublingInit);

const combos = [[1, 2], [3]].sequence(Array);
assert<Eq<typeof combos, number[][]>>();
const viaOf = [["a"], ["b", "c"]].sequence(Array.of);
assert<Eq<typeof viaOf, string[][]>>();
const traversed = [1, 2].traverse(Array, (x) => [x, -x]);
assert<Eq<typeof traversed, number[][]>>();
const other = [1].traverse({ of: (v: unknown) => ({ wrapped: v }) }, (x) => ({ ap: x }));
assert<Eq<typeof other, unknown>>();
// @ts-expect-error F must be an applicative representative: a string is none
[1, 2].traverse("Array", (x) => [x]);
// @ts-expect-error an applicative representative is required
[[1]].sequence();

const d = new Date(0);
d.advance({ days: 1, hours: 2 });
d.rewind({ milliseconds: 5 });
d.advance({});
const known: (keyof DateDeltaLike)[] = ["years", "months", "weeks", "days", "hours", "minutes", "seconds", "milliseconds"];
assert<Eq<keyof DateDeltaLike, "years" | "months" | "weeks" | "days" | "hours" | "minutes" | "seconds" | "milliseconds">>();
assert<Eq<Parameters<Date["advance"]>[0]["days"], number | undefined>>();
void known;
