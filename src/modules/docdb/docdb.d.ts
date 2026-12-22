/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:docdb
/** dyna:docdb — embedded MongoDB-semantics store (query, update, index, aggregate, vector/text search, change streams) over partitioned mmap (path enables disk mode).
 *  No internal WAL: for disk crash durability enable filesystem-level WAL/journaling/CoW (APFS, ZFS, Btrfs, ext4/XFS) and call persist({ full: true }). Unknown option keys throw TypeError. */
declare module "dyna:docdb" {
    import type { Path } from "dyna:file";
    /** The same class as dyna:serialize's ObjectId. */
    class ObjectId {
        /** No argument generates a fresh id; a 24-hex string, 12 bytes or an ObjectId copies one. */
        constructor(id?: string | ByteSource | ObjectId);
        toHexString(): string;
        /** True for an ObjectId or hex string naming the same 12 bytes. */
        equals(other: ObjectId | string): boolean;
        /** Embedded creation time, second precision. */
        getTimestamp(): Date;
    }

    /** A value a document field can hold (dyna:serialize BSON mapping: int32-valued numbers store as int32, BigInt as int64). */
    type DocValue = string | number | bigint | boolean | null | Date | RegExp | Uint8Array | ObjectId
        | import("dyna:serialize").Timestamp | import("dyna:serialize").Decimal128 | import("dyna:serialize").Binary
        | import("dyna:serialize").MinKey | import("dyna:serialize").MaxKey | readonly DocValue[] | { [key: string]: DocValue | undefined };
    /** Any document; the default schema of an untyped Collection. */
    type Doc = { [key: string]: DocValue | undefined };
    /** A document as stored: _id is always present (an ObjectId unless the schema fixes its type) and stored first. */
    type DocWithId<T> = T extends { _id: infer I } ? T & { _id: I } : T & { _id: ObjectId };
    /** An insertable document: _id may be left out (an ObjectId is generated) unless the schema fixes a non-ObjectId _id. */
    type DocInsert<T> = T extends { _id: infer I } ? ObjectId extends I ? Omit<T, "_id"> & { _id?: I } : T : T & { _id?: ObjectId };

    type DocPrev = [never, 0, 1, 2, 3, 4];
    type DocElem<V> = V extends readonly (infer E)[] ? E : never;
    type DocIsObj<V> = V extends Date | RegExp | Uint8Array | ObjectId | ByteSource | readonly unknown[] ? false : V extends object ? true : false;
    /** Every dotted path of T up to 5 levels, through arrays (element fields and numeric indexes, as MongoDB). */
    type DocPaths<T, D extends number = 5> = [D] extends [never] ? never : string extends keyof T ? string : T extends readonly (infer E)[]
        ? `${number}` | DocPaths<E, D> | `${number}.${DocPaths<E, DocPrev[D]>}`
        : DocIsObj<T> extends true ? { [K in keyof T & string]-?: K | (DocSub<NonNullable<T[K]>, DocPrev[D]> extends infer S extends string ? [S] extends [never] ? never : `${K}.${S}` : never) }[keyof T & string] : never;
    type DocSub<V, D extends number> = V extends readonly (infer E)[] ? `${number}` | DocPaths<E, D> | `${number}.${DocPaths<E, DocPrev[D]>}` : DocIsObj<V> extends true ? DocPaths<V, D> : never;
    /** The value at a dotted path; through an array it is the element value (any element may match); unknown when the path leaves the schema. */
    type DocPathValue<T, P extends string> = T extends readonly (infer E)[]
        ? P extends `${number}` ? E : P extends `${number}.${infer R}` ? DocPathValue<E, R> : DocPathValue<E, P>
        : P extends `${infer K}.${infer R}` ? K extends keyof T ? DocPathValue<NonNullable<T[K]>, R> | (undefined extends T[K] ? undefined : never) : unknown
        : P extends keyof T ? T[P] : unknown;
    /** Paths whose value is numeric (for $inc, $mul). */
    type DocNumericPaths<T> = { [P in DocPaths<T>]: NonNullable<DocPathValue<T, P>> extends number | bigint ? P : never }[DocPaths<T>];
    /** Paths whose value is an array (for $push, $addToSet, $pull, $pop). */
    type DocArrayPaths<T> = { [P in DocPaths<T>]: NonNullable<DocPathValue<T, P>> extends readonly unknown[] ? P : never }[DocPaths<T>];

    /** BSON type names and numbers accepted by $type (query and expression). */
    type DocBsonType = "double" | "string" | "object" | "array" | "binData" | "undefined" | "objectId" | "bool" | "date" | "null"
        | "regex" | "dbPointer" | "javascript" | "symbol" | "javascriptWithScope" | "int" | "timestamp" | "long" | "decimal"
        | "minKey" | "maxKey" | "number" | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 | 19 | -1 | 127;
    /** Query operators on one field. Range operators compare in BSON type order ($gt 5 never matches a string). */
    type DocFieldOps<V> = {
        $eq?: V | DocElem<V>; $ne?: V | DocElem<V> | null;
        $gt?: V | DocElem<V>; $gte?: V | DocElem<V>; $lt?: V | DocElem<V>; $lte?: V | DocElem<V>;
        $in?: readonly (V | DocElem<V> | RegExp | null)[]; $nin?: readonly (V | DocElem<V> | RegExp | null)[];
        $exists?: boolean; $type?: DocBsonType | readonly DocBsonType[];
        $regex?: [Extract<V | DocElem<V>, string>] extends [never] ? never : RegExp | string; $options?: string;
        $mod?: [Extract<V | DocElem<V>, number | bigint>] extends [never] ? never : readonly [divisor: number, remainder: number];
        $size?: [DocElem<V>] extends [never] ? never : number;
        $all?: [DocElem<V>] extends [never] ? never : readonly (DocElem<V> | { $elemMatch: DocFilter<DocElem<V>> })[];
        $elemMatch?: [DocElem<V>] extends [never] ? never : DocIsObj<DocElem<V>> extends true ? DocFilter<DocElem<V>> : DocFieldOps<DocElem<V>>;
        $not?: DocFieldOps<V> | RegExp;
    };
    /** A condition on one field: a value (array fields also match one element), a RegExp for strings, or operators. */
    type DocCondition<V> = V | DocElem<V> | (Extract<V | DocElem<V>, string> extends never ? never : RegExp) | DocFieldOps<V> | null;
    /** A query filter over T: dotted paths with conditions plus $and/$or/$nor; an undefined value is skipped. Nesting > 200 levels is RangeError. */
    type DocFilter<T = Doc> = { [P in DocPaths<DocWithId<T>>]?: DocCondition<DocPathValue<DocWithId<T>, P>> } & {
        $and?: readonly DocFilter<T>[]; $or?: readonly DocFilter<T>[]; $nor?: readonly DocFilter<T>[]; $comment?: string;
    };

    type DocPositional<T> = `${DocArrayPaths<T>}.$` | `${DocArrayPaths<T>}.$[]` | `${DocArrayPaths<T>}.$.${string}` | `${DocArrayPaths<T>}.$[].${string}`;
    type DocSetMap<T> = { [P in DocPaths<T>]?: DocPathValue<T, P> } & { [P in DocPositional<T>]?: DocValue };
    type DocPushMod<E> = E | { $each: readonly E[]; $position?: number; $slice?: number; $sort?: 1 | -1 | { [k: string]: 1 | -1 } };
    /** Update operators ($ = first matched array position, $[] = every element; filtered $[<id>] is refused). Fields an
     *  update adds are appended in lexicographic path order; int32 overflow widens to int64, int64 to double. */
    type DocUpdate<T = Doc> = {
        $set?: DocSetMap<T>; $setOnInsert?: DocSetMap<T>;
        $unset?: { [P in DocPaths<T> | DocPositional<T>]?: "" | 1 | true };
        $inc?: { [P in DocNumericPaths<T>]?: number | bigint }; $mul?: { [P in DocNumericPaths<T>]?: number | bigint };
        $min?: DocSetMap<T>; $max?: DocSetMap<T>;
        $rename?: { [P in DocPaths<T>]?: string };
        $push?: { [P in DocArrayPaths<T>]?: DocPushMod<DocElem<NonNullable<DocPathValue<T, P>>>> };
        $addToSet?: { [P in DocArrayPaths<T>]?: DocElem<NonNullable<DocPathValue<T, P>>> | { $each: readonly DocElem<NonNullable<DocPathValue<T, P>>>[] } };
        $pull?: { [P in DocArrayPaths<T>]?: DocCondition<DocElem<NonNullable<DocPathValue<T, P>>>> | DocFilter<DocElem<NonNullable<DocPathValue<T, P>>>> };
        $pullAll?: { [P in DocArrayPaths<T>]?: readonly DocElem<NonNullable<DocPathValue<T, P>>>[] };
        $pop?: { [P in DocArrayPaths<T>]?: 1 | -1 };
        $currentDate?: { [P in DocPaths<T>]?: true | { $type: "date" | "timestamp" } };
    };

    /** Projection: all-inclusion or all-exclusion (only _id may be excluded from an inclusion; mixing is ProjectionMixed 31254). */
    type DocProjection<T = Doc> = { [P in DocPaths<DocWithId<T>>]?: 0 | 1 | boolean };
    type DocTop<P> = P extends `${infer K}.${string}` ? K : P;
    type DocIncluded<Pr> = { [K in keyof Pr]: Pr[K] extends 1 | true ? K : never }[keyof Pr] & string;
    type DocExcluded<Pr> = { [K in keyof Pr]: Pr[K] extends 0 | false ? K : never }[keyof Pr] & string;
    /** The document shape a projection yields: an inclusion keeps the named fields (+ _id unless excluded), an exclusion drops them. */
    type DocProjected<T, Pr> = [DocIncluded<Pr>] extends [never]
        ? Omit<DocWithId<T>, Extract<DocExcluded<Pr>, keyof DocWithId<T>>>
        : Pick<DocWithId<T>, Extract<DocTop<DocIncluded<Pr>> | (Pr extends { _id: 0 | false } ? never : "_id"), keyof DocWithId<T>>>;
    /** Sort or index key pattern: dotted paths with 1 (ascending) or -1 (descending); an index takes up to 32 fields. */
    type DocSort<T = Doc> = { [P in DocPaths<DocWithId<T>>]?: 1 | -1 };

    /** find/findOne/count options; skip/limit are non-negative integers (limit 0 = no limit). */
    interface FindOptions<T = Doc, Pr extends DocProjection<T> = DocProjection<T>> {
        projection?: Pr;
        sort?: DocSort<T>;
        skip?: number;
        limit?: number;
    }
    interface WriteResult { acknowledged: true }
    interface UpdateResult<T = Doc> extends WriteResult {
        matchedCount: number;
        modifiedCount: number;
        upsertedCount: number;
        upsertedId: DocWithId<T>["_id"] | null;
    }
    /** bulkWrite counts; upsertedIds maps operation index to the new _id. */
    interface BulkWriteResult<T = Doc> extends WriteResult {
        insertedCount: number; matchedCount: number; modifiedCount: number; deletedCount: number; upsertedCount: number;
        upsertedIds: Record<number, DocWithId<T>["_id"]>;
    }
    /** One bulkWrite operation (MongoDB driver shape). */
    type DocBulkOp<T = Doc> =
        | { insertOne: { document: DocInsert<T> } }
        | { updateOne: { filter: DocFilter<T>; update: DocUpdate<T>; upsert?: boolean } }
        | { updateMany: { filter: DocFilter<T>; update: DocUpdate<T>; upsert?: boolean } }
        | { replaceOne: { filter: DocFilter<T>; replacement: DocInsert<T>; upsert?: boolean } }
        | { deleteOne: { filter: DocFilter<T> } }
        | { deleteMany: { filter: DocFilter<T> } };
    /** An index spec as listIndexes reports it (_id_ first). */
    interface DocIndexSpec<T = Doc> {
        v: 2; key: DocSort<T>; name: string;
        unique?: boolean; sparse?: boolean; partialFilterExpression?: DocFilter<T>;
    }
    /** explain() output; winningPlan.stage is one of the planner stages. */
    interface DocExplain {
        queryPlanner: {
            namespace: string; parsedQuery: Doc; rejectedPlans: DocPlan[];
            winningPlan: DocPlan;
        };
        executionStats: { nReturned: number; totalKeysExamined: number; totalDocsExamined: number; executionTimeMicros: number };
    }
    /** One planner stage; the detail keys depend on the stage, so their values are unknown. */
    interface DocPlan {
        stage: "IDHACK" | "EOF" | "COLLSCAN" | "SORT" | "FETCH" | "IXSCAN" | "AND_SORTED" | "OR";
        inputStage?: DocPlan; inputStages?: DocPlan[]; indexName?: string; keyPattern?: Doc; [detail: string]: unknown;
    }

    /** Error names and codes (MongoDB numbering; 1000xx are dyna:docdb's own). */
    interface DocErrorCodes {
        InternalError: 1; BadValue: 2; FailedToParse: 9; TypeMismatch: 14; NamespaceNotFound: 26; IndexNotFound: 27;
        PathNotViable: 28; ConflictingUpdateOperators: 40; NamespaceExists: 48; ImmutableField: 66; InvalidOptions: 72;
        IndexOptionsConflict: 85; IndexKeySpecsConflict: 86; DocumentValidationFailure: 121; ExceededMemoryLimit: 146;
        CannotIndexParallelArrays: 171; ChangeStreamHistoryLost: 286; NotWritablePrimary: 10107; BSONObjectTooLarge: 10334; DuplicateKey: 11000;
        PathCollision: 31250; ProjectionMixed: 31254; InvalidSnapshotFile: 100001; SnapshotIOError: 100002; RegexTimeout: 100003;
        DataCorruption: 100004; DirtyShutdown: 100005; LockFailed: 100006;
    }
    type DocErrorName = keyof DocErrorCodes;
    /** Every database-level failure; bulkWrite/insertMany failures also carry writeErrors and the counts that applied.
     *  A $regex runs under a 100M backtracking-step budget (RegexTimeout); a result document over 16 MiB is 10334. */
    class DocDBError extends Error {
        constructor(message?: string, code?: number);
        readonly code: DocErrorCodes[DocErrorName] | 40324 | 168 | 16608 | (number & {});
        readonly codeName: DocErrorName | "UnknownError";
        readonly writeErrors?: { index: number; code: number; codeName: DocErrorName | "UnknownError"; errmsg: string }[];
        readonly result?: Partial<BulkWriteResult>;
    }

    /** "$path" field reference to a dotted path of T. */
    type DocFieldRef<T> = `$${DocPaths<T>}`;
    /** Aggregation variables. */
    type DocVar = "$$ROOT" | "$$CURRENT" | "$$REMOVE" | "$$NOW" | `$$${string}`;
    type DocA<T> = DocExpr<T>;
    /** An aggregation expression over input documents T (date parts are UTC); a missing $map/$filter/$switch/$cond parameter other than `as`, or a field name holding NUL, rejects. */
    type DocExpr<T> =
        | DocFieldRef<T> | DocVar | string | number | bigint | boolean | null | Date | ObjectId
        | { $literal: DocValue }
        | { $add: readonly DocA<T>[] } | { $subtract: readonly [DocA<T>, DocA<T>] } | { $multiply: readonly DocA<T>[] }
        | { $divide: readonly [DocA<T>, DocA<T>] } | { $mod: readonly [DocA<T>, DocA<T>] } | { $pow: readonly [DocA<T>, DocA<T>] }
        | { $abs: DocA<T> } | { $ceil: DocA<T> } | { $floor: DocA<T> } | { $sqrt: DocA<T> } | { $round: DocA<T> | readonly [DocA<T>, DocA<T>] }
        | { $ln: DocA<T> | readonly [DocA<T>] } | { $log10: DocA<T> | readonly [DocA<T>] }
        | { $log: readonly [DocA<T>, DocA<T>] } | { $exp: DocA<T> | readonly [DocA<T>] }
        | { $trunc: DocA<T> | readonly [DocA<T>] | readonly [DocA<T>, DocA<T>] }
        | { $bitAnd: readonly DocA<T>[] } | { $bitOr: readonly DocA<T>[] }
        | { $bitXor: readonly DocA<T>[] } | { $bitNot: DocA<T> | readonly [DocA<T>] }
        | { $eq: readonly [DocA<T>, DocA<T>] } | { $ne: readonly [DocA<T>, DocA<T>] } | { $gt: readonly [DocA<T>, DocA<T>] }
        | { $gte: readonly [DocA<T>, DocA<T>] } | { $lt: readonly [DocA<T>, DocA<T>] } | { $lte: readonly [DocA<T>, DocA<T>] }
        | { $cmp: readonly [DocA<T>, DocA<T>] }
        | { $and: readonly DocA<T>[] } | { $or: readonly DocA<T>[] } | { $not: DocA<T> | readonly [DocA<T>] }
        | { $cond: readonly [DocA<T>, DocA<T>, DocA<T>] | { if: DocA<T>; then: DocA<T>; else: DocA<T> } }
        | { $ifNull: readonly DocA<T>[] }
        | { $switch: { branches: readonly { case: DocA<T>; then: DocA<T> }[]; default?: DocA<T> } }
        | { $concat: readonly DocA<T>[] } | { $toLower: DocA<T> } | { $toUpper: DocA<T> } | { $strLenCP: DocA<T> }
        | { $substr: readonly [DocA<T>, DocA<T>, DocA<T>] } | { $substrCP: readonly [DocA<T>, DocA<T>, DocA<T>] }
        | { $split: readonly [DocA<T>, DocA<T>] }
        | { $trim: DocA<T> | readonly [DocA<T>] | { input: DocA<T>; chars?: DocA<T> } }
        | { $ltrim: DocA<T> | readonly [DocA<T>] | { input: DocA<T>; chars?: DocA<T> } }
        | { $rtrim: DocA<T> | readonly [DocA<T>] | { input: DocA<T>; chars?: DocA<T> } }
        | { $strcasecmp: readonly [DocA<T>, DocA<T>] }
        | { $replaceOne: { input: DocA<T>; find: DocA<T>; replacement: DocA<T> } }
        | { $replaceAll: { input: DocA<T>; find: DocA<T>; replacement: DocA<T> } }
        | { $regexMatch: { input: DocA<T> } & ({ regex: RegExp; options?: never } | { regex: DocA<T>; options?: DocA<T> }) }
        | { $regexFind: { input: DocA<T> } & ({ regex: RegExp; options?: never } | { regex: DocA<T>; options?: DocA<T> }) }
        | { $regexFindAll: { input: DocA<T> } & ({ regex: RegExp; options?: never } | { regex: DocA<T>; options?: DocA<T> }) }
        | { $size: DocA<T> } | { $arrayElemAt: readonly [DocA<T>, DocA<T>] } | { $first: DocA<T> } | { $last: DocA<T> }
        | { $in: readonly [DocA<T>, DocA<T>] } | { $concatArrays: readonly DocA<T>[] } | { $isArray: DocA<T> | readonly [DocA<T>] }
        | { $slice: readonly [DocA<T>, DocA<T>] | readonly [DocA<T>, DocA<T>, DocA<T>] }
        | { $reverseArray: DocA<T> | readonly [DocA<T>] }
        | { $indexOfArray: readonly [DocA<T>, DocA<T>] | readonly [DocA<T>, DocA<T>, DocA<T>]
            | readonly [DocA<T>, DocA<T>, DocA<T>, DocA<T>] }
        | { $range: readonly [DocA<T>, DocA<T>] | readonly [DocA<T>, DocA<T>, DocA<T>] }
        | { $allElementsTrue: DocA<T> | readonly [DocA<T>] }
        | { $anyElementTrue: DocA<T> | readonly [DocA<T>] }
        | { $setUnion: readonly DocA<T>[] } | { $setIntersection: readonly DocA<T>[] }
        | { $setDifference: readonly [DocA<T>, DocA<T>] }
        | { $setEquals: readonly [DocA<T>, ...DocA<T>[]] } | { $setIsSubset: readonly [DocA<T>, DocA<T>] }
        | { $map: { input: DocA<T>; as?: string; in: DocA<T> } } | { $filter: { input: DocA<T>; as?: string; cond: DocA<T>; limit?: DocA<T> } }
        | { $sum: DocA<T> | readonly DocA<T>[] } | { $avg: DocA<T> | readonly DocA<T>[] }
        | { $min: DocA<T> | readonly DocA<T>[] } | { $max: DocA<T> | readonly DocA<T>[] }
        | { $mergeObjects: DocA<T> | readonly DocA<T>[] } | { $objectToArray: DocA<T> }
        | { $arrayToObject: DocA<T> | readonly [DocA<T>] }
        | { $type: DocA<T> } | { $toString: DocA<T> } | { $toInt: DocA<T> } | { $toLong: DocA<T> } | { $toDouble: DocA<T> } | { $toBool: DocA<T> }
        | { $year: DocA<T> } | { $month: DocA<T> } | { $dayOfMonth: DocA<T> } | { $hour: DocA<T> } | { $minute: DocA<T> }
        | { $second: DocA<T> } | { $millisecond: DocA<T> } | { $dayOfWeek: DocA<T> } | { $dayOfYear: DocA<T> }
        | { readonly [field: string]: DocA<T> };
    /** The result type of expression E over T (int+int stays int; $divide and $avg are double); unknown for user variables ($$x),
     *  unresolved paths and operators whose result depends on the data. */
    type DocExprType<T, E> =
        E extends "$$ROOT" | "$$CURRENT" ? T : E extends "$$NOW" ? Date : E extends "$$REMOVE" ? undefined
        : E extends `$$${string}` ? unknown
        : E extends `$${infer P}` ? (P extends DocPaths<T> ? DocPathValue<T, P> : unknown)
        : E extends string | number | bigint | boolean | null | Date | ObjectId ? E
        : E extends { $literal: infer L } ? L
        : E extends { $add: unknown } | { $subtract: unknown } | { $multiply: unknown } | { $divide: unknown } | { $mod: unknown } | { $pow: unknown }
            | { $abs: unknown } | { $ceil: unknown } | { $floor: unknown } | { $sqrt: unknown } | { $round: unknown }
            | { $ln: unknown } | { $log10: unknown } | { $log: unknown } | { $exp: unknown }
            | { $size: unknown } | { $strLenCP: unknown } | { $strcasecmp: unknown } | { $indexOfArray: unknown }
            | { $cmp: unknown } | { $sum: unknown } | { $avg: unknown } | { $toInt: unknown } | { $toDouble: unknown }
            | { $year: unknown } | { $month: unknown } | { $dayOfMonth: unknown } | { $hour: unknown } | { $minute: unknown } | { $second: unknown }
            | { $millisecond: unknown } | { $dayOfWeek: unknown } | { $dayOfYear: unknown } ? number
        : E extends { $toLong: unknown } | { $trunc: unknown }
            | { $bitAnd: unknown } | { $bitOr: unknown } | { $bitXor: unknown } | { $bitNot: unknown } ? number | bigint
        : E extends { $eq: unknown } | { $ne: unknown } | { $gt: unknown } | { $gte: unknown } | { $lt: unknown } | { $lte: unknown }
            | { $and: unknown } | { $or: unknown } | { $not: unknown } | { $in: unknown } | { $isArray: unknown }
            | { $toBool: unknown } | { $allElementsTrue: unknown } | { $anyElementTrue: unknown }
            | { $setEquals: unknown } | { $setIsSubset: unknown } | { $regexMatch: unknown } ? boolean
        : E extends { $regexFind: unknown } ? { match: string; idx: number; captures: (string | null)[] } | null
        : E extends { $regexFindAll: unknown } ? { match: string; idx: number; captures: (string | null)[] }[]
        : E extends { $concat: unknown } | { $toLower: unknown } | { $toUpper: unknown } | { $substr: unknown } | { $substrCP: unknown }
            | { $trim: unknown } | { $ltrim: unknown } | { $rtrim: unknown }
            | { $replaceOne: unknown } | { $replaceAll: unknown }
            | { $toString: unknown } | { $type: unknown } ? string
        : E extends { $split: unknown } ? string[]
        : E extends { $range: unknown } ? (number | bigint)[]
        : E extends { $cond: readonly [unknown, infer A, infer B] } ? DocExprType<T, A> | DocExprType<T, B>
        : E extends { $cond: { then: infer A; else: infer B } } ? DocExprType<T, A> | DocExprType<T, B>
        : E extends { $ifNull: readonly [infer A, ...infer R] } ? NonNullable<DocExprType<T, A>> | DocExprType<T, R[number]>
        : E extends { $switch: { branches: readonly { then: infer A }[]; default?: infer D } } ? DocExprType<T, A> | DocExprType<T, D>
        : E extends { $arrayElemAt: readonly [infer A, unknown] } | { $first: infer A } | { $last: infer A } ? DocElem<DocExprType<T, A>>
        : E extends { $slice: readonly [infer A, ...unknown[]] } | { $concatArrays: readonly [infer A, ...unknown[]] }
            | { $reverseArray: infer A } ? DocExprType<T, A>
        : E extends { $min: infer A } | { $max: infer A } ? (A extends readonly unknown[] ? DocExprType<T, A[number]> : DocElem<DocExprType<T, A>> | Exclude<DocExprType<T, A>, readonly unknown[]>)
        : E extends { $map: unknown } | { $filter: unknown } | { $concatArrays: unknown }
            | { $setUnion: unknown } | { $setIntersection: unknown } | { $setDifference: unknown } ? unknown[]
        : E extends { $objectToArray: unknown } ? { k: string; v: unknown }[]
        : E extends { $mergeObjects: unknown } | { $arrayToObject: unknown } ? Doc
        : E extends { readonly [k: string]: unknown } ? { -readonly [K in keyof E]: DocExprType<T, E[K]> }
        : unknown;

    /** $group accumulators. */
    type DocAccumulator<T> =
        | { $sum: DocExpr<T> } | { $avg: DocExpr<T> } | { $min: DocExpr<T> } | { $max: DocExpr<T> }
        | { $first: DocExpr<T> } | { $last: DocExpr<T> } | { $push: DocExpr<T> }
        | { $addToSet: DocExpr<T> } | { $count: {} }
        | { $stdDevPop: DocExpr<T> } | { $stdDevSamp: DocExpr<T> };
    type DocAccType<T, A> =
        A extends { $sum: unknown } | { $avg: unknown } | { $count: unknown }
            | { $stdDevPop: unknown } | { $stdDevSamp: unknown } ? number
        : A extends { $min: infer E } | { $max: infer E } | { $first: infer E } | { $last: infer E } ? DocExprType<T, E>
        : A extends { $push: infer E } | { $addToSet: infer E } ? DocExprType<T, E>[]
        : unknown;
    /** $project / $addFields value: 0|1|true|false keeps or drops; anything else is a computed expression. */
    type DocProjectSpec<T> = { readonly [field: string]: 0 | 1 | boolean | DocExpr<T> };
    /** $unwind argument: "$arrayPath" or the long form. */
    type DocUnwind<T> = `$${DocArrayPaths<T>}` | { path: `$${DocArrayPaths<T>}`; includeArrayIndex?: string; preserveNullAndEmptyArrays?: boolean };
    /** $vectorSearch stage (clean-room exact scan; cosine=(1+cos)/2, euclidean=1/(1+l2), dotProduct=dot). */
    interface DocVectorSearchStage<T = Doc> {
        index?: string;
        path: DocPaths<T>;
        queryVector: readonly number[];
        limit: number;
        numCandidates?: number;
        filter?: DocFilter<T>;
        exact?: boolean;
        metric?: "cosine" | "euclidean" | "dotProduct";
        /** Stored vector precision for cached vector blocks ("f64" default, "f32" halves disk/RAM). */
        precision?: "f64" | "f32";
        scoreField?: string;
    }
    /** $search stage (clean-room over DynaJS Block-Max WAND BM25; default limit=100; uses ftsk query syntax). */
    type DocSearchStage<T = Doc> = {
        index?: string;
        limit?: number;
        defaultOperator?: "or" | "and";
        scoreField?: string;
    } & (
        | { text: { query: string; path: DocPaths<T> | readonly DocPaths<T>[] }; query?: never; path?: never }
        | { query: string; path: DocPaths<T> | readonly DocPaths<T>[]; text?: never }
    );
    /** Sub-pipeline allowed inside $rankFusion (search head plus optional $skip/$limit). */
    type DocRankFusionSubStage<T = Doc> =
        | { $vectorSearch: DocVectorSearchStage<T> }
        | { $search: DocSearchStage<T> }
        | { $skip: number }
        | { $limit: number };
    /** $rankFusion stage (clean-room Reciprocal Rank Fusion over DynaJS dyn_vec_rrf; default k=60). */
    interface DocRankFusionStage<T = Doc> {
        input: { pipelines: { readonly [name: string]: readonly DocRankFusionSubStage<T>[] } };
        combination?: { weights?: { readonly [name: string]: number } };
        k?: number;
        scoreDetails?: boolean;
        scoreField?: string;
    }
    /** Pipeline head stages allowed only at index 0 of Collection.aggregate(). */
    type DocHeadStage<T = Doc, S extends DocSchemas = DocAnySchemas> =
        | { $vectorSearch: DocVectorSearchStage<T> }
        | { $search: DocSearchStage<T> }
        | { $rankFusion: DocRankFusionStage<T> }
        | DocStage<T, S>;
    /** Equality join stage specification ($lookup). */
    interface DocLookupStage<T = Doc, S extends DocSchemas = DocAnySchemas> {
        from: keyof S & string;
        localField: DocPaths<T>;
        foreignField: string;
        as: string;
    }
    /** Recursive breadth-first graph traversal join specification ($graphLookup). */
    type DocGraphLookupStage<T = Doc, S extends DocSchemas = DocAnySchemas> = {
        [F in keyof S & string]: {
            from: F;
            startWith: DocExpr<T>;
            connectFromField: string;
            connectToField: string;
            as: string;
            maxDepth?: number;
            depthField?: string;
            restrictSearchWithMatch?: DocFilter<S[F]>;
        };
    }[keyof S & string];
    /** One aggregation stage over input documents T ($lookup is equality-only; $graphLookup runs BFS). */
    type DocStage<T = Doc, S extends DocSchemas = DocAnySchemas> =
        | { $match: DocFilter<T> }
        | { $project: DocProjectSpec<T> }
        | { $addFields: DocProjectSpec<T> } | { $set: DocProjectSpec<T> }
        | { $unset: DocPaths<T> | readonly DocPaths<T>[] }
        | { $unwind: DocUnwind<T> }
        | { $group: { _id: DocExpr<T> } & { readonly [field: string]: DocAccumulator<T> | DocExpr<T> } }
        | { $bucket: { groupBy: DocExpr<T>; boundaries: readonly (number | string | Date)[]; default?: DocValue; output?: { readonly [field: string]: DocAccumulator<T> } } }
        | { $sortByCount: DocExpr<T> }
        | { $sort: DocSort<T> | { readonly [field: string]: 1 | -1 } }
        | { $skip: number } | { $limit: number } | { $count: string }
        | { $lookup: DocLookupStage<T, S> }
        | { $graphLookup: DocGraphLookupStage<T, S> }
        | { $facet: { readonly [output: string]: readonly DocStage<T, S>[] } }
        | { $replaceRoot: { newRoot: DocExpr<T> } } | { $replaceWith: DocExpr<T> };

    type DocUnwound<T, P extends string, A> = Omit<T, DocTop<P>> & {
        [K in DocTop<P>]: P extends `${string}.${string}` ? unknown : A extends { preserveNullAndEmptyArrays: true } ? DocElem<NonNullable<DocPathValue<T, P>>> | null | undefined : DocElem<NonNullable<DocPathValue<T, P>>>;
    } & (A extends { includeArrayIndex: infer I extends string } ? { [K in I]: number | null } : {});
    type DocProjectOut<T, Pr> = [{ [K in keyof Pr]: Pr[K] extends 1 | true ? K : never }[keyof Pr]] extends [never]
        ? [{ [K in keyof Pr]: Pr[K] extends 0 | false ? never : K }[keyof Pr]] extends [never]
            ? Omit<T, Extract<keyof Pr, keyof T>>
            : DocComputed<T, Pr> & ("_id" extends keyof T ? Pr extends { _id: 0 | false } ? {} : { _id: T["_id" & keyof T] } : {})
        : DocComputed<T, Pr> & ("_id" extends keyof T ? Pr extends { _id: 0 | false } ? {} : { _id: T["_id" & keyof T] } : {});
    type DocComputed<T, Pr> = { -readonly [K in keyof Pr as Pr[K] extends 0 | false ? never : K]: Pr[K] extends 1 | true ? (K extends DocPaths<T> ? DocPathValue<T, K & string> : unknown) : DocExprType<T, Pr[K]> };
    type DocGroupOut<T, G> = { -readonly [K in keyof G]: K extends "_id" ? DocExprType<T, G[K]> : DocAccType<T, G[K]> };
    /** The output document type of one stage applied to T. */
    type DocScoreKey<O> = O extends { scoreField: infer F extends string }
        ? (string extends F ? "_searchScore" : F) : "_searchScore";
    type DocScoreDetails = {
        value: number;
        details: { inputPipelineName: string; rank: number; weight: number; value: number }[];
    };
    type DocWithScore<T, O> = Omit<T, DocScoreKey<O>> & { [K in DocScoreKey<O>]: number };
    type DocStageOut<T, St, S extends DocSchemas> =
        St extends { $vectorSearch: infer V } ? DocWithScore<T, V>
        : St extends { $search: infer Q } ? DocWithScore<T, Q>
        : St extends { $rankFusion: infer R }
            ? (R extends { scoreDetails: true }
                ? Omit<DocWithScore<T, R>, "scoreDetails"> & { scoreDetails: DocScoreDetails }
                : DocWithScore<T, R>)
        : St extends { $match: unknown } | { $sort: unknown } | { $skip: unknown } | { $limit: unknown } ? T
        : St extends { $project: infer Pr } ? DocProjectOut<T, Pr>
        : St extends { $addFields: infer Pr } | { $set: infer Pr } ? Omit<T, keyof Pr> & DocComputed<T, Pr>
        : St extends { $unset: infer U } ? Omit<T, Extract<DocTop<U extends readonly (infer X)[] ? X : U>, string>>
        : St extends { $unwind: `$${infer P}` } ? DocUnwound<T, P, {}>
        : St extends { $unwind: { path: `$${infer P}` } & infer A } ? DocUnwound<T, P, A>
        : St extends { $group: infer G } ? DocGroupOut<T, G>
        : St extends { $bucket: { output: infer O } } ? { _id: unknown } & DocGroupOut<T, O>
        : St extends { $bucket: unknown } ? { _id: unknown; count: number }
        : St extends { $sortByCount: infer E } ? { _id: DocExprType<T, E>; count: number }
        : St extends { $count: infer N extends string } ? { [K in N]: number }
        : St extends { $lookup: { from: infer F; as: infer A extends string } }
            ? T & { [K in A]: DocWithId<F extends keyof S ? S[F] : Doc>[] }
        : St extends { $graphLookup: { from: infer F; as: infer A extends string; depthField: infer D extends string } }
            ? T & { [K in A]: (Omit<DocWithId<F extends keyof S ? S[F] : Doc>, D> & { [DK in D]: number })[] }
        : St extends { $graphLookup: { from: infer F; as: infer A extends string } }
            ? T & { [K in A]: DocWithId<F extends keyof S ? S[F] : Doc>[] }
        : St extends { $facet: infer F } ? { -readonly [K in keyof F]: DocPipelineOut<T, F[K], S>[] }
        : St extends { $replaceRoot: { newRoot: infer E } } | { $replaceWith: infer E } ? DocExprType<T, E>
        : Doc;
    /** The output document type of a whole pipeline (folded stage by stage); a non-literal Stage[] yields Doc. */
    type DocPipelineOut<T, P, S extends DocSchemas = DocAnySchemas> =
        P extends readonly [] ? T
        : P extends readonly [infer St, ...infer R] ? DocPipelineOut<DocStageOut<T, St, S>, R, S>
        : Doc;

    /** A document type bound: any object type; Doc would reject interfaces (no index signature). */
    type DocShape = object;
    /** A schema map for a Database: collection name -> document type (types $lookup and db.collection(name)). */
    type DocSchemas = DocShape;
    type DocAnySchemas = { [collection: string]: Doc };

    /** A change event: insert/replace carry fullDocument, update carries updateDescription (and fullDocument under
     *  updateLookup, null once deleted), delete only documentKey, drop ns only, invalidate neither; _id is the resume token. */
    type ChangeEvent<T = Doc> = { _id: { _data: string }; wallTime: Date } & (
        | { operationType: "insert" | "replace"; ns: { db: string; coll: string }; documentKey: { _id: DocWithId<T>["_id"] }; fullDocument: DocWithId<T> }
        | { operationType: "update"; ns: { db: string; coll: string }; documentKey: { _id: DocWithId<T>["_id"] }; updateDescription: { updatedFields: { [path: string]: DocValue }; removedFields: string[] }; fullDocument?: DocWithId<T> | null }
        | { operationType: "delete"; ns: { db: string; coll: string }; documentKey: { _id: DocWithId<T>["_id"] } }
        | { operationType: "drop"; ns: { db: string; coll: string } }
        | { operationType: "invalidate" });
    /** watch() options; resumeAfter/startAfter take an event _id or resumeToken and deliver every later event. */
    interface WatchOptions {
        fullDocument?: "default" | "updateLookup";
        resumeAfter?: { _data: string };
        startAfter?: { _data: string };
    }
    /** watch() pipeline stages ($match/$project/$addFields/$set/$unset/$replaceRoot/$replaceWith; others BadValue 2). */
    type DocWatchStage<T = Doc> = Extract<DocStage<ChangeEvent<T>>, { $match: unknown } | { $project: unknown } | { $addFields: unknown } | { $set: unknown } | { $unset: unknown } | { $replaceRoot: unknown } | { $replaceWith: unknown }>;
    /** An open change stream over a bounded per-collection ring (changeStreamCapacity, default 4096, memory only);
     *  a reader that falls out of the ring, or a token from before recording/a drop/another Database, is HistoryLost 286. */
    class ChangeStream<E = ChangeEvent> implements AsyncIterable<E>, DynResource {
        /** Streams come from watch(); calling this throws. */
        constructor();
        /** The next event, waiting for a write; { done: true } once closed or invalidated; pending calls resolve in order. */
        next(): Promise<IteratorResult<E>>;
        /** The next ready event or null; throws on HistoryLost; refused while a next() waits. */
        tryNext(): E | null;
        /** Ends the stream; waiting next() calls resolve done. Idempotent. A pending next() blocks Database.close(). */
        close(): void;
        /** Alias for close(); idempotent synchronous teardown. */
        dispose(): void;
        /** Calls close() on scope exit (`using`). */
        [Symbol.dispose](): void;
        /** Closes the stream and resolves once complete (`await using`). */
        [Symbol.asyncDispose](): Promise<void>;
        return(): Promise<IteratorResult<E>>;
        /** Token of the last event read (or the start point), for watch([], { resumeAfter }). */
        readonly resumeToken: { _data: string };
        /** True once closed, invalidated, or detached from a closed Database. */
        readonly closed: boolean;
        [Symbol.asyncIterator](): ChangeStream<E>;
    }

    /** Snapshot result. File: header {"DYNADOC\0", v1, created ms, sections, CRC32C} + sections {kind, length, CRC32C}
     *  + footer {"DYNAEND\0", length, count, CRC32C of CRCs}; indexes are rebuilt on load; any damage is 100001. */
    interface PersistResult { path: string; bytes: number; collections: number; documents: number }

    /** Options for new Database(opts?); defaults to anonymous in-memory partitioned mmap, or disk mode implicitly when path is set. */
    interface DocDBOptions {
        /** Database name (default "test"; must not be empty or contain NUL, '.', or '/'). */
        name?: string;
        changeStreamCapacity?: number;
        /** Directory path for persistent partitioned mmap storage (in-memory anonymous mmap when omitted; fails if db.mds exists). */
        path?: Path | string;
        /** Data partition size in bytes (power of 2 in [65536, 67108864], default 65536). */
        partitionSize?: number;
        /** Meta-index partition size in bytes (power of 2 in [16384, 16777216], default 16384). */
        metaPartitionSize?: number;
        /** Database-wide resident budget in bytes (>= 65536; clamped to >= partitionSize) for CLOCK eviction across all stores. */
        maxResidentBytes?: number;
        /** Hint the OS to populate mapped pages up front. */
        preload?: boolean;
    }
    /** Options for Database.open(opts); verifies catalog and all stores synchronously on open. */
    interface DocOpenOptions {
        /** Existing disk database directory path (required). */
        path: Path | string;
        changeStreamCapacity?: number;
        /** Open with shared lock and refuse all writes with NotWritablePrimary (10107); works on 0555/0444 directories. */
        readOnly?: boolean;
        /** Hint the OS to populate mapped pages up front. */
        preload?: boolean;
        /** Optional expected data partition size in bytes; mismatches throw InvalidOptions (2). */
        partitionSize?: number;
        /** Optional expected meta-index partition size in bytes; mismatches throw InvalidOptions (2). */
        metaPartitionSize?: number;
        /** Database-wide resident budget in bytes (>= 65536; clamped to >= partitionSize) for CLOCK eviction. */
        maxResidentBytes?: number;
    }
    /** Options for Database.load(opts); loads a snapshot file into a new in-memory Database. */
    interface DocLoadOptions {
        /** Snapshot file path (required). */
        path: Path | string;
        changeStreamCapacity?: number;
        /** Data partition size in bytes for the loaded in-memory database (power of 2 in [65536, 67108864], default 65536). */
        partitionSize?: number;
        /** Meta-index partition size in bytes for the loaded in-memory database (power of 2 in [16384, 16777216], default 16384). */
        metaPartitionSize?: number;
        /** Database-wide resident budget in bytes (>= 65536; clamped to >= partitionSize). */
        maxResidentBytes?: number;
        /** Hint the OS to populate mapped pages up front. */
        preload?: boolean;
    }
    /** Options for db.persist({ full? }). */
    interface DocPersistOptions {
        /** When true, issues a full device flush barrier (F_FULLFSYNC on macOS / fsync+dir on Linux); default false lets the OS flush. */
        full?: boolean;
    }
    /** Partitioned mmap storage statistics across document, _id, index, and vector stores. */
    interface DocMmapStats {
        /** True when backed by a disk directory, false for anonymous in-memory mmap. */
        isDisk: boolean;
        /** True when opened with readOnly: true. */
        readOnly: boolean;
        /** Configured data partition size in bytes. */
        partitionSize: number;
        /** Configured meta-index partition size in bytes. */
        metaPartitionSize: number;
        /** Configured database-wide resident budget in bytes (0 = unbounded). */
        maxResidentBytes: number;
        /** Total on-disk file bytes across slabs, metadata, and large-doc files (0 in memory mode). */
        diskBytes: number;
        /** Currently mmap-mapped slab and metadata bytes across stores. */
        mappedBytes: number;
        /** OS-reported resident RAM bytes across mapped slabs (advised cold by evictCold() / CLOCK eviction). */
        residentBytes: number;
        /** Dirty partitions pending persist(). */
        dirtyPages: number;
        /** Active partitions allocated across stores. */
        partitionCount: number;
        /** Active 64 MiB slab files across stores. */
        slabCount: number;
        /** Cumulative persist() flush count across stores. */
        persistCount: number;
    }

    /** A collection of T documents; created by its first write or createCollection. Reads of a missing collection, and
     *  writes that change nothing, answer as empty and do not create it (dropIndex there is NamespaceNotFound 26). */
    class Collection<T extends DocShape = Doc, S extends DocSchemas = DocAnySchemas> {
        /** Collections come from db.collection(name); calling this throws. */
        constructor();
        readonly name: string;
        /** Adds an ObjectId _id when absent (the argument is not modified). */
        insertOne(doc: DocInsert<T>): WriteResult & { insertedId: DocWithId<T>["_id"] };
        /** ordered (default true) stops at the first failure; any failure throws DocDBError with writeErrors after applying the rest. */
        insertMany(docs: readonly DocInsert<T>[], opts?: { ordered?: boolean }): WriteResult & { insertedCount: number; insertedIds: Record<number, DocWithId<T>["_id"]> };
        /** Matches in sort order (else slot order) after skip/limit; a sort+limit on an indexed field walks the index and stops early. */
        find<const Pr extends DocProjection<T> = {}>(filter?: DocFilter<T>, opts?: FindOptions<T, Pr>): DocProjected<T, Pr>[];
        findOne<const Pr extends DocProjection<T> = {}>(filter?: DocFilter<T>, opts?: FindOptions<T, Pr>): DocProjected<T, Pr> | null;
        /** Matches after skip/limit; one $eq/$in/range on a single-field non-multikey index counts postings without reading documents. */
        countDocuments(filter?: DocFilter<T>, opts?: { skip?: number; limit?: number }): number;
        estimatedDocumentCount(): number;
        /** Distinct values of a dotted field among the matches, array elements individually, first-seen order. */
        distinct<const P extends DocPaths<DocWithId<T>>>(field: P, filter?: DocFilter<T>): (DocElem<DocPathValue<DocWithId<T>, P>> | Exclude<DocPathValue<DocWithId<T>, P>, readonly unknown[]>)[];
        /** Updates the first match (in sort order); upsert inserts the filter's equality fields with the update applied. */
        updateOne(filter: DocFilter<T>, update: DocUpdate<T>, opts?: { upsert?: boolean; sort?: DocSort<T> }): UpdateResult<T>;
        /** Updates every match; a unique-index violation stops there with earlier documents applied. */
        updateMany(filter: DocFilter<T>, update: DocUpdate<T>, opts?: { upsert?: boolean }): UpdateResult<T>;
        /** Replaces the first match keeping its _id (a different _id is ImmutableField 66). */
        replaceOne(filter: DocFilter<T>, replacement: DocInsert<T>, opts?: { upsert?: boolean }): UpdateResult<T>;
        deleteOne(filter: DocFilter<T>): WriteResult & { deletedCount: number };
        deleteMany(filter: DocFilter<T>): WriteResult & { deletedCount: number };
        /** Updates the first match in sort order; returns it before (default) or after, or null; throws if a replaced RegExp wrote to the collection while the match was decoded. */
        findOneAndUpdate<const Pr extends DocProjection<T> = {}>(filter: DocFilter<T>, update: DocUpdate<T>, opts?: FindOptions<T, Pr> & { upsert?: boolean; returnDocument?: "before" | "after" }): DocProjected<T, Pr> | null;
        /** As findOneAndUpdate, with a whole replacement document; same throws. */
        findOneAndReplace<const Pr extends DocProjection<T> = {}>(filter: DocFilter<T>, replacement: DocInsert<T>, opts?: FindOptions<T, Pr> & { upsert?: boolean; returnDocument?: "before" | "after" }): DocProjected<T, Pr> | null;
        /** Deletes the first match in sort order and returns it, or null; throws if a replaced RegExp wrote to the collection while the match was decoded. */
        findOneAndDelete<const Pr extends DocProjection<T> = {}>(filter: DocFilter<T>, opts?: FindOptions<T, Pr>): DocProjected<T, Pr> | null;
        /** ordered (default true) stops at the first failure. */
        bulkWrite(ops: readonly DocBulkOp<T>[], opts?: { ordered?: boolean }): BulkWriteResult<T>;
        /** Builds an index (up to 32 fields) and returns its name (default "a_1_b_-1"); same spec again is a no-op, same name other spec 85/86. */
        createIndex(keys: DocSort<T>, opts?: { name?: string; unique?: boolean; sparse?: boolean; partialFilterExpression?: DocFilter<T> }): string;
        /** By name or key pattern; the implicit _id_ index cannot be dropped. */
        dropIndex(nameOrKeys: string | DocSort<T>): void;
        listIndexes(): DocIndexSpec<T>[];
        /** Plans and runs the query; reports the winning and rejected plans and execution stats. */
        explain(filter?: DocFilter<T>, opts?: FindOptions<T>): DocExplain;
        /** Runs a pipeline; output type is inferred stage by stage. A leading $match/$sort/$skip/$limit uses indexes; inputs of
         *  2048+ documents run on the default pool unless a $match or expression uses regex. Failures reject (40324/168/16608). */
        aggregate<const P extends readonly []
            | readonly [DocHeadStage<DocWithId<T>, S>, ...DocStage<DocWithId<T>, S>[]]
            | readonly DocStage<DocWithId<T>, S>[]>(pipeline: P): Promise<DocPipelineOut<DocWithId<T>, P, S>[]>;
        /** A change stream over this collection (need not exist yet), from now or after a resume token. */
        watch(pipeline?: readonly DocWatchStage<T>[], opts?: WatchOptions): ChangeStream<ChangeEvent<T>>;
        /** Snapshot of this collection alone. {fsync} (default true) syncs file and directory, F_FULLFSYNC on Darwin. */
        persist(path: Path | string, opts?: { fsync?: boolean }): Promise<PersistResult>;
        /** Compacts dead document, index, and vector partitions off the JS thread; holds exclusive db lock (sync ops throw TypeError). */
        compact(): Promise<void>;
        /** Verifies CRC32C checksums and structural invariants off the JS thread; rejects DataCorruption (100004) on damage. */
        verify(): Promise<void>;
        /** Partitioned mmap storage statistics for this collection. */
        mmapStats(): DocMmapStats;
        /** Drops the collection and its indexes; false when it did not exist. */
        drop(): boolean;
    }
    /** A partitioned mmap-backed MongoDB-semantics database (in-memory by default, or disk-backed via path).
     *  Exclusive maintenance ops (persist/compact/verify/load) block concurrent sync ops with TypeError; close() waits or refuses active jobs. */
    class Database<S extends DocSchemas = DocAnySchemas> implements DynResource {
        /** Pure JSON options: name defaults to "test"; omit path for anonymous in-memory mmap, or pass a fresh path for disk mode. */
        constructor(opts?: DocDBOptions);
        /** Opens an existing disk-backed Database directory via { path, ... } with full CRC32C verification (throws 100004/100005/100006). */
        static open<S extends DocSchemas = DocAnySchemas>(opts: DocOpenOptions): Database<S>;
        /** Reads a snapshot into a new in-memory Database via { path, ... } (name restored); any damage rejects InvalidSnapshotFile 100001. */
        static load<S extends DocSchemas = DocAnySchemas>(opts: DocLoadOptions): Promise<Database<S>>;
        readonly name: string;
        /** A handle on a collection, which need not exist yet; typed by S, or explicitly with collection<T>(name). */
        collection<N extends keyof S & string>(name: N): Collection<S[N] & DocShape, S>;
        collection<T extends DocShape = Doc>(name: string): Collection<T, S>;
        /** Creates an empty collection (NamespaceExists 48 when present); options are persisted. */
        createCollection<N extends keyof S & string>(name: N, opts?: { changeStreamCapacity?: number }): Collection<S[N] & DocShape, S>;
        createCollection<T extends DocShape = Doc>(name: string, opts?: { changeStreamCapacity?: number }): Collection<T, S>;
        listCollections(): (keyof S & string)[];
        dropCollection(name: keyof S & string | string): boolean;
        /** Flushes dirty partitioned mmap state to disk (no-op in memory mode; rejects 10107 on readOnly). Argument errors throw synchronously. */
        persist(opts?: DocPersistOptions): Promise<void>;
        /** Every collection to one snapshot file off the JS thread; later writes are not in it. {fsync}: as Collection.persist. */
        persist(path: Path | string, opts?: { fsync?: boolean }): Promise<PersistResult>;
        /** Compacts dead document, index, and vector partitions across all collections off the JS thread (rejects 10107 on readOnly). */
        compact(): Promise<void>;
        /** Verifies CRC32C checksums and structural invariants across catalog and stores (rejects DataCorruption 100004 on damage). */
        verify(): Promise<void>;
        /** Evicts cold unpinned slabs back to disk across all collections (no-op in memory mode; skips pinned async jobs). */
        evictCold(): void;
        /** Partitioned mmap storage statistics summed across all collections. */
        mmapStats(): DocMmapStats;
        /** Replaces the database with a snapshot (merge: true replaces only collections in the file; throws 10107 on readOnly). */
        load(path: Path | string, opts?: { merge?: boolean }): Promise<PersistResult>;
        /** A stream over every collection in write order; a drop is a "drop" event and does not end it. */
        watch(pipeline?: readonly DocWatchStage<S[keyof S]>[], opts?: WatchOptions): ChangeStream<ChangeEvent<S[keyof S] & DocShape>>;
        stats(): { collections: number; documents: number; dataBytes: number; indexes: number; indexEntries: number; retiredBytes: number; pinnedSnapshots: number };
        /** Flushes dirty metadata and clears the DIRTY flag cleanly without hard fsync; refused while async jobs run or from a nested hook. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
