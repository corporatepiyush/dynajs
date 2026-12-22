// tests/types/shared: the slice-3 shared aliases (AllowSharedBufferSource ScalarLike EnvMap MimeParams QueryMap) pinned at every use; a loosened alias or use goes red. Runtime proof: tests/types/test_types_serialize_probe.js.
import { ASN1 } from "dyna:asn1";
import { index, stringify as csvStringify, CSVFile } from "dyna:csv";
import { Env } from "dyna:config";
import { formEncode, formDecode } from "dyna:url";
import { contentTypeParse } from "dyna:http";
import type { AppRequest, ContentType } from "dyna:http";
import type { ImapBodyPart } from "dyna:imap";
import type { SmtpMessage } from "dyna:smtp";
import type { ImapClient } from "dyna:imap";
import type { PostgreSQL } from "dyna:postgres";
import type { Redis } from "dyna:redis";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

assert<Eq<Parameters<typeof ASN1.decode>[0], ByteSource | SharedArrayBuffer>>();
assert<Eq<Parameters<typeof index>[0], string | AllowSharedBufferSource | import("dyna:file").Path>>();
assert<Eq<SmtpMessage["data"], string | AllowSharedBufferSource>>();
assert<Eq<Parameters<ImapClient["append"]>[1], string | AllowSharedBufferSource>>();
assert<Eq<Parameters<PostgreSQL["copyFrom"]>[1], string | AllowSharedBufferSource | Iterable<string | AllowSharedBufferSource> | AsyncIterable<string | AllowSharedBufferSource>>>();
assert<Eq<Parameters<Redis["command"]>[1], string | number | bigint | AllowSharedBufferSource>>();

type Scalar = string | number | boolean | bigint | null | undefined;
assert<Eq<Parameters<typeof csvStringify>[0], Scalar[][] | Record<string, Scalar>[]>>();
assert<Eq<Parameters<typeof formEncode>[0], Record<string, Scalar>>>();
assert<Eq<Parameters<CSVFile["addRow"]>[0], { rows: Scalar[][] | Record<string, Scalar>[]; strict?: boolean; durable?: boolean } | Scalar[]>>();

assert<Eq<ReturnType<typeof Env.parse>, Record<string, string>>>();
assert<Eq<Parameters<typeof Env.stringify>[0], Record<string, string>>>();
assert<Eq<ContentType["parameters"], Record<string, string>>>();
assert<Eq<ImapBodyPart["params"], Record<string, string>>>();
assert<Eq<AppRequest["query"], Record<string, string>>>();
assert<Eq<ReturnType<typeof formDecode>, Record<string, string>>>();
const ct = contentTypeParse("text/html; charset=utf-8");
const cs: string | undefined = ct?.parameters["charset"];
void cs;
// a DataView is accepted by every AllowSharedBufferSource reader
const dv: AllowSharedBufferSource = new DataView(new ArrayBuffer(1));
void dv;
