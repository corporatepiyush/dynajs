// tests/types/shared: the shared aliases of src/types/prelude.d.ts (SerializedBytes, BufferSourceLike, JSONObject, HeaderMap, EnvMap, AttrMap, RectLike) and the DynResource contract, pinned where each module uses them (tsc --strict --noEmit).
// Every @ts-expect-error is a runtime throw (runtime behaviour re-probed when authored; see REPORT types2).
import { LinearRegression } from "dyna:ml";
import { SortedSet } from "dyna:structures";
import { Graph } from "dyna:graph";
import { read, write } from "dyna:posix";
import { HTTPClient } from "dyna:http";
import { env } from "dyna:sys";
import { stdout } from "dyna:sys";
import type { TCPConn } from "dyna:net";
import type { WireGuardUdp } from "dyna:wireguard";
import type { SFTPFile } from "dyna:sftp";
import type { SSHExec, SSHSession } from "dyna:ssh";
import type { FetcherResponse, FetcherStream } from "dyna:scrape";
import type { XMLElement } from "dyna:xml";
import type { HTMLElement } from "dyna:html";
import type { ContentBlock, RequestOptions, AIFileUpload } from "dyna:ai";
import type * as raylib from "dyna:raylib";
import type * as sdl from "dyna:sdl";
import type * as ui from "dyna:ui";
import type { Tensor, SafeTensors, BertEncoder, CrossEncoder } from "dyna:nn";
import type { ChangeStream } from "dyna:docdb";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

assert<Eq<SerializedBytes, Uint8Array | ArrayBuffer>>();
assert<Eq<Parameters<typeof LinearRegression.deserialize>[0], SerializedBytes>>();
assert<Eq<Parameters<typeof SortedSet.deserialize>[0], SerializedBytes>>();
assert<Eq<Parameters<typeof Graph.deserialize>[0], SerializedBytes>>();
SortedSet.deserialize(new Uint8Array(8));
SortedSet.deserialize(new ArrayBuffer(8));
// @ts-expect-error a DataView is TypeError
SortedSet.deserialize(new DataView(new ArrayBuffer(8)));
// @ts-expect-error a string is TypeError
Graph.deserialize("x");

assert<Eq<BufferSourceLike, ArrayBufferView | ArrayBuffer>>();
assert<Eq<Parameters<typeof read>[1], BufferSourceLike>>();
assert<Eq<Parameters<typeof write>[1], BufferSourceLike | string>>();
read(0, new DataView(new ArrayBuffer(1)));
read(0, new Float32Array(1));
// @ts-expect-error a string buffer is TypeError
read(0, "x");

assert<Eq<ReturnType<typeof stdout>, WritableStream<BufferSourceLike | string>>>();
assert<Eq<ReturnType<TCPConn["streams"]>["writable"], WritableStream<BufferSourceLike | string>>>();
assert<Eq<Parameters<WireGuardUdp["send"]>[0], BufferSourceLike | string>>();
assert<Eq<Parameters<SFTPFile["write"]>[0], string | BufferSourceLike>>();
assert<Eq<Parameters<SSHExec["write"]>[0], string | BufferSourceLike>>();

assert<Eq<JSONObject, { [key: string]: JSONValue | undefined }>>();
const block: ContentBlock = { type: "tool_use", id: "t", name: "n", input: { a: 1, b: [1, "x", null], c: { d: true }, e: undefined } };
assert<Eq<NonNullable<ContentBlock["input"]>, JSONObject>>();
void block;
const up: AIFileUpload = { data: new Float32Array(2), filename: "f" };
assert<Eq<AIFileUpload["data"], BufferSourceLike | string>>();
void up;

assert<Eq<HeaderMap, Record<string, string>>>();
assert<Eq<Parameters<HTTPClient["get"]>[1], HeaderMap | undefined>>();
assert<Eq<NonNullable<RequestOptions["headers"]>, HeaderMap>>();
assert<Eq<EnvMap, Record<string, string>>>();
assert<Eq<ReturnType<typeof env>, EnvMap>>();
assert<Eq<SSHSession["env"], EnvMap>>();
assert<Eq<FetcherResponse["headers"], HeaderMap>>();
assert<Eq<FetcherStream["headers"], HeaderMap>>();
assert<Eq<AttrMap, Record<string, string>>>();
assert<Eq<XMLElement["attrs"], AttrMap>>();
assert<Eq<HTMLElement["attrs"], AttrMap>>();

assert<Eq<RectLike, { x: number; y: number; width: number; height: number }>>();
assert<Eq<raylib.Rect, RectLike>>();
assert<Eq<sdl.Rect, RectLike>>();
assert<Eq<ui.Rect, RectLike>>();

assert<Eq<Tensor extends DynResource ? 1 : 0, 1>>();
assert<Eq<SafeTensors extends DynResource ? 1 : 0, 1>>();
assert<Eq<BertEncoder extends DynResource ? 1 : 0, 1>>();
assert<Eq<CrossEncoder extends DynResource ? 1 : 0, 1>>();
assert<Eq<raylib.Window extends DynResource ? 1 : 0, 1>>();
assert<Eq<raylib.Texture extends DynResource ? 1 : 0, 1>>();
assert<Eq<sdl.Window extends DynResource ? 1 : 0, 1>>();
assert<Eq<sdl.Gamepad extends DynResource ? 1 : 0, 1>>();
assert<Eq<ui.Context extends DynResource ? 1 : 0, 1>>();
assert<Eq<ChangeStream extends DynResource ? 1 : 0, 0>>();
function useScoped(t: Tensor, c: ui.Context) { using a = t; using b = c; void [a, b]; }
void useScoped;
