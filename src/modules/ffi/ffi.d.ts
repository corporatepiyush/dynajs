/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:ffi
/** dyna:ffi — bounded pointers, owned native memory, struct layouts and register-only C calls (x86-64 and arm64 Unix). */
declare module "dyna:ffi" {
    /** Primitive C ABI types. "ptr" is const void*, "mutptr" is void*, "cstring" is const char*. */
    type FFIPrimitiveType =
        | "void" | "bool"
        | "i8" | "u8" | "i16" | "u16" | "i32" | "u32" | "i64" | "u64"
        | "f32" | "f64"
        | "usize" | "isize"
        | "ptr" | "mutptr" | "cstring";

    /** A struct or union field holds a primitive (except void) or a nested layout, read and written as bytes. */
    type FFIType = FFIPrimitiveType | StructLayout | UnionLayout;

    type FFIJSValue<T extends FFIType> =
        T extends "void" ? void :
        T extends "bool" ? boolean :
        T extends "i8" | "u8" | "i16" | "u16" | "i32" | "u32" | "f32" | "f64" ? number :
        T extends "i64" | "u64" | "usize" | "isize" ? bigint :
        T extends "ptr" | "mutptr" ? Pointer :
        T extends "cstring" ? string | null :
        T extends StructLayout | UnionLayout ? Uint8Array :
        never;

    /** Read-only pointer argument; a byte source is borrowed for the call and refused on nonblocking calls. */
    type FFIPointerInput = Pointer | OwnedBuffer | OwnedPointer | BufferSource | null;
    /** Writable pointer argument; refuses immutable and shared buffers. */
    type FFIMutPointerInput = Pointer | OwnedBuffer | OwnedPointer | WritableBufferSource | null;

    type FFIArgInput<T extends FFIType> =
        T extends "ptr" ? FFIPointerInput :
        T extends "mutptr" ? FFIMutPointerInput :
        T extends "cstring" ? string | Pointer | OwnedBuffer | OwnedPointer | Uint8Array | null :
        T extends "i64" | "u64" | "usize" | "isize" ? bigint | number :
        FFIJSValue<T>;

    /** A call passes at most 6 integer or pointer and 8 floating-point arguments, all in registers; a struct is passed by pointer. */
    interface FFIFunctionSpec<
        Args extends readonly FFIPrimitiveType[] = readonly FFIPrimitiveType[],
        Ret extends FFIPrimitiveType = FFIPrimitiveType,
        NonBlocking extends boolean = false,
    > {
        args: Args;
        returns: Ret;
        /** Runs off the JS thread and returns a promise; arguments must be Pointer, OwnedBuffer, OwnedPointer or strings. */
        nonblocking?: NonBlocking;
        /** Captures C `errno` right after the call for lastErrno() (default false). */
        errno?: boolean;
        /** Marks a variadic C function: the count of leading fixed arguments in `args` (not on macOS arm64). */
        fixedArgs?: number;
    }

    type FFIBoundFunction<Spec extends FFIFunctionSpec> =
        Spec extends FFIFunctionSpec<infer Args, infer Ret, infer NB>
            ? (...args: { [K in keyof Args]: Args[K] extends FFIType ? FFIArgInput<Args[K]> : never }) =>
                NB extends true ? Promise<FFIJSValue<Ret>> : FFIJSValue<Ret>
            : never;

    const SUFFIX: ".dylib" | ".so";

    /** Opaque native pointer. One from an OwnedBuffer, FFIArena or Callback is bounded and is poisoned when its owner ends. */
    class Pointer {
        private constructor();
        static readonly NULL: Pointer;
        readonly address: bigint;
        readonly isNull: boolean;
        /** Known accessible span in bytes, or null for a foreign C pointer. */
        readonly byteLength: number | null;
        /** True once the owning OwnedBuffer, FFIArena, OwnedPointer or Callback has been closed. */
        readonly poisoned: boolean;
        /** A shifted Pointer; a bounded pointer throws RangeError if the offset leaves [0, byteLength]. */
        offset(bytes: number | bigint): Pointer;
        equals(other: Pointer): boolean;
        /** Typed reads and writes at `byteOffset` (default 0); TypeError on NULL or poisoned, RangeError past byteLength. */
        readI8(byteOffset?: number): number;
        readU8(byteOffset?: number): number;
        readI16(byteOffset?: number): number;
        readU16(byteOffset?: number): number;
        readI32(byteOffset?: number): number;
        readU32(byteOffset?: number): number;
        readI64(byteOffset?: number): bigint;
        readU64(byteOffset?: number): bigint;
        readF32(byteOffset?: number): number;
        readF64(byteOffset?: number): number;
        readPtr(byteOffset?: number): Pointer;
        /** Reads a NUL-terminated UTF-8 string of at most `maxBytes` (default min(byteLength, 1 MiB)); RangeError if no NUL. */
        readCString(byteOffset?: number, maxBytes?: number): string;
        writeI8(value: number, byteOffset?: number): void;
        writeU8(value: number, byteOffset?: number): void;
        writeI16(value: number, byteOffset?: number): void;
        writeU16(value: number, byteOffset?: number): void;
        writeI32(value: number, byteOffset?: number): void;
        writeU32(value: number, byteOffset?: number): void;
        writeI64(value: bigint | number, byteOffset?: number): void;
        writeU64(value: bigint | number, byteOffset?: number): void;
        writeF32(value: number, byteOffset?: number): void;
        writeF64(value: number, byteOffset?: number): void;
        writePtr(value: FFIPointerInput, byteOffset?: number): void;
        /** Copies `byteLength` bytes into a new Uint8Array. */
        copyBytes(byteLength: number, byteOffset?: number): Uint8Array;
        /** Copies `dst.byteLength` bytes into `dst` and returns the count. */
        copyInto(dst: WritableBufferSource, byteOffset?: number): number;
        /** Lends `fn` a Uint8Array over the span and detaches it when `fn` returns or throws. */
        withView<R>(byteLength: number, fn: (view: Uint8Array) => R, byteOffset?: number): R;
        toString(): string;
    }

    /** Aligned native memory counted in dyna:sys memoryUsage().nativeSize; close() poisons `pointer` and detaches `bytes`. */
    class OwnedBuffer implements DynResource {
        private constructor();
        readonly pointer: Pointer;
        readonly byteLength: number;
        readonly bytes: Uint8Array;
        /** close() and collection wipe the memory before it is freed. */
        wipeOnClose(): this;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Runs a C destructor (a function pointer) or a JS function on close(); it never runs on collection. */
    class OwnedPointer implements DynResource {
        constructor(pointer: Pointer, destructor: Pointer | ((ptr: Pointer) => void));
        readonly pointer: Pointer;
        /** Gives up ownership without running the destructor and returns the raw Pointer. */
        release(): Pointer;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Bump-allocated native arena; close() and reset() poison every Pointer it issued. */
    class FFIArena implements DynResource {
        /** `initialBytes` 1024..64 MiB (default 16 KiB); `maxBytes` caps growth (default 64 MiB). */
        constructor(opts?: { initialBytes?: number; maxBytes?: number; wipeOnClose?: boolean });
        alloc(byteLength: number, opts?: { zero?: boolean; align?: number }): Pointer;
        cstring(text: string): Pointer;
        /** Copies `src` into arena memory and returns a bounded Pointer. */
        copy(src: AllowSharedBufferSource): Pointer;
        /** Restarts the bump cursor and poisons every Pointer issued so far; the chunks are kept. */
        reset(): void;
        readonly usedBytes: number;
        readonly capacityBytes: number;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    interface StructFieldSpec {
        name: string;
        type: FFIType;
        /** Inline array length (1..65536, default 1); a u8 array reads as a Uint8Array. */
        length?: number;
    }

    /** C struct layout with the host compiler's alignment and padding rules. */
    class StructLayout {
        constructor(fields: readonly StructFieldSpec[], opts?: { packed?: boolean });
        readonly size: number;
        readonly align: number;
        readonly fields: ReadonlyArray<{ name: string; offset: number; size: number; align: number; length: number }>;
        offsetOf(field: string): number;
        /** A zeroed OwnedBuffer for `count` structs (default 1). */
        alloc(count?: number): OwnedBuffer;
        read(source: Pointer | OwnedBuffer | OwnedPointer | ByteSource, byteOffset?: number): Record<string, unknown>;
        /** Writes the given fields only; an unknown field name is a TypeError and nothing is written. */
        write(target: Pointer | OwnedBuffer | OwnedPointer | WritableBufferSource, values: Record<string, unknown>, byteOffset?: number): void;
    }

    /** C union layout: every field at offset 0, size rounded up to the largest alignment. */
    class UnionLayout {
        constructor(fields: readonly StructFieldSpec[]);
        readonly size: number;
        readonly align: number;
        readonly fields: ReadonlyArray<{ name: string; size: number; align: number; length: number }>;
        alloc(count?: number): OwnedBuffer;
        readField(source: Pointer | OwnedBuffer | OwnedPointer | ByteSource, field: string, byteOffset?: number): unknown;
        writeField(target: Pointer | OwnedBuffer | OwnedPointer | WritableBufferSource, field: string, value: unknown, byteOffset?: number): void;
    }

    /** A C function pointer for a JS function, from a pool of 32 trampolines per return kind. It runs only on the thread that made it;
     *  a throw is passed to `onError` and the C caller gets zero. */
    class Callback<
        Args extends readonly FFIPrimitiveType[] = readonly FFIPrimitiveType[],
        Ret extends FFIPrimitiveType = FFIPrimitiveType,
    > implements DynResource {
        constructor(
            spec: { args: Args; returns: Ret; threadsafe?: false; onError?: (err: unknown) => void },
            fn: (...args: { [K in keyof Args]: Args[K] extends FFIType ? FFIJSValue<Args[K]> : never }) => FFIJSValue<Ret>,
        );
        readonly pointer: Pointer;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    interface LibraryOpenOptions {
        /** Allows a bare library name to resolve through the OS search path (default false: an absolute path is required). */
        allowSearchPath?: boolean;
        /** Expected lowercase hex SHA-256 of the file, checked before dlopen; it does not stop a swap after the check. */
        sha256?: string;
        /** RTLD_LAZY instead of RTLD_NOW. */
        lazy?: boolean;
    }

    class Library<S extends Record<string, FFIFunctionSpec> = Record<string, FFIFunctionSpec>> implements DynResource {
        private constructor();
        /** Opens a library (RTLD_LOCAL) and binds every symbol of `symbols`; null opens the process itself (needs --ffi-allow-unsafe). */
        static open<const S extends Record<string, FFIFunctionSpec>>(
            path: string | import("dyna:file").Path | null,
            symbols: S,
            opts?: LibraryOpenOptions,
        ): Library<S>;
        readonly symbols: { readonly [K in keyof S]: FFIBoundFunction<S[K]> };
        /** The raw address of a symbol, or null if absent. */
        symbol(name: string): Pointer | null;
        /** Typed access to an exported C global; a cstring global reads as a Pointer. */
        global<T extends Exclude<FFIType, "void">>(name: string, type: T): { get(): FFIJSValue<T>; set(value: FFIArgInput<T>): void };
        /** Refuses (TypeError) while a nonblocking call on this library is unsettled. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** A zeroed (zero: false to skip), aligned (power of two, default 16) native buffer of up to 1 GiB. */
    function alloc(byteLength: number, opts?: { zero?: boolean; align?: number; wipeOnClose?: boolean }): OwnedBuffer;
    function cstring(text: string, opts?: { wipeOnClose?: boolean }): OwnedBuffer;
    function sizeof(type: FFIType): number;
    function alignof(type: FFIType): number;
    function copy(dst: Pointer | OwnedBuffer | OwnedPointer | WritableBufferSource, src: Pointer | OwnedBuffer | OwnedPointer | AllowSharedBufferSource, byteLength: number): void;
    /** The errno captured by the last `errno: true` call on this thread. */
    function lastErrno(): number;

    /** Every function throws Error("dyna:ffi: requires --ffi-allow-unsafe") unless the process started with that flag. */
    namespace unsafe {
        /** Forges an unbounded Pointer from a raw 64-bit address. */
        function pointerFromAddress(address: bigint): Pointer;
        /** The address of a byte source's memory, bounded to its length; the caller keeps it alive and unresized. */
        function pointerOf(buffer: BufferSource, byteOffset?: number): Pointer;
        /** Binds a function pointer to a signature. */
        function bindFunction<const Spec extends FFIFunctionSpec>(ptr: Pointer, spec: Spec): FFIBoundFunction<Spec>;
    }
}
