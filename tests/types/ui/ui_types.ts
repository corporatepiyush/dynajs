// tests/types/ui: compile-time contract of src/modules/ui/ui.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { Context } from "dyna:ui";
import type { Renderer } from "dyna:sdl";
import type { Window } from "dyna:raylib";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

declare const renderer: Renderer;
declare const window: Window;
new Context({ width: 10, height: 10 });
new Context({ target: renderer, present: false });
new Context({ target: window, clock: "manual" });
// @ts-expect-error a target that is neither a Renderer nor a Window is TypeError (C: ui-module.c attach refusal)
new Context({ target: {} });
assert<Eq<NonNullable<ConstructorParameters<typeof Context>[0]["target"]>, Renderer | Window>>();
