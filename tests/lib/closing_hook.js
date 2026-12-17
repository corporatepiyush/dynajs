// tests/lib/closing_hook.js -- a callback that closes its owner and then keeps using its own closure: if the native
// called it without holding a reference, the close frees the running function and the reads after it fault.
// take() hands out a new function and keeps no reference to it: pass it straight to the native.
export const churn = () => { const a = []; for (let i = 0; i < 2000; i++) a.push({ i, s: "x".repeat(i % 64), f: () => i }); return a.length; };
export function closingHook(close, ret) {
    const seen = { calls: 0, after: 0 };
    const take = () => {
        const keep = { list: [1, 2, 3], tag: "kept" };
        return function hook(x) {
            seen.calls++;
            close(x);
            churn();
            if (keep.tag === "kept") seen.after += keep.list.length;
            return ret;
        };
    };
    return { take, seen };
}
