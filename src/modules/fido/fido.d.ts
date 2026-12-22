/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:fido
/** CTAP 2.3 client for FIDO2 security keys over USB HID: getInfo, makeCredential, getAssertion, PIN/UV auth protocols 1 & 2,
 *  PIN management, CTAP 2.1 credentialManagement, and extensions. HID I/O runs off the JS thread; signatures are not verified here. */
declare module "dyna:fido" {
    /** A FIDO HID interface (usage page 0xF1D0); `path` is what `new Authenticator(path)` takes. */
    export interface HidDevice {
        path: string;
        vendorId: number;
        productId: number;
        product: string;
        manufacturer: string;
    }

    /** Enumerates the security keys present, without opening them for writing. */
    export function listDevices(): Promise<HidDevice[]>;

    /** 64-byte CTAPHID packets. `read` settles within `timeoutMs` with one packet, or null when none arrived;
     *  a `read` that never settles stalls the call past its timeout. */
    export interface Transport {
        read(timeoutMs: number): Uint8Array | null | Promise<Uint8Array | null>;
        write(packet: Uint8Array): void | Promise<void>;
    }

    export interface Info {
        aaguid: string;
        versions: string[];
        extensions?: string[];
        options?: Record<string, boolean>;
        maxMsgSize?: number;
        pinUvAuthProtocols?: number[];
        maxCredentialCountInList?: number;
        maxCredentialIdLength?: number;
        transports?: string[];
        algorithms?: { type: string; alg: number }[];
        forcePINChange?: boolean;
        minPINLength?: number;
        firmwareVersion?: number;
        remainingDiscoverableCredentials?: number;
    }

    export interface Options {
        /** Whole-call deadline including the wait for a touch, 1..600000; default 30000. */
        timeoutMs?: number;
    }

    export interface AuthOptions extends Options {
        /** NFC-normalized before use; the copy here is wiped, a string you pass cannot be (a Uint8Array you can wipe).
         *  A wrong PIN costs one of the key's retries; never retried automatically. */
        pin?: string | Uint8Array;
        /** Use the key's built-in user verification (fingerprint) instead of a PIN. */
        uv?: boolean;
    }

    export interface MakeCredentialExtensions {
        credProtect?: 1 | 2 | 3;
        hmacSecret?: boolean;
        minPinLength?: boolean;
    }

    export interface MakeCredentialExtensionOutputs {
        credProtect?: number;
        hmacSecret?: boolean;
        minPinLength?: number;
    }

    export interface MakeCredentialOptions extends AuthOptions {
        /** 32 bytes: SHA-256 of clientDataJSON, or of whatever the relying party signs over. */
        clientDataHash: Uint8Array;
        rp: { id: string; name?: string };
        user: { id: Uint8Array; name?: string; displayName?: string };
        /** COSE algorithms in preference order; default [-49, -48, -8, -7] (ML-DSA-65, ML-DSA-44, Ed25519, ES256). */
        algorithms?: number[];
        /** Credential ids (at most 64) that must not already be on the key. */
        excludeList?: Uint8Array[];
        /** Ask for a discoverable credential (passkey). */
        residentKey?: boolean;
        extensions?: MakeCredentialExtensions;
    }

    export interface AuthFlags {
        signCount: number;
        userPresent: boolean;
        userVerified: boolean;
        backupEligible: boolean;
        backupState: boolean;
    }

    export interface Credential extends AuthFlags {
        fmt: string;
        authData: Uint8Array;
        /** The attestation statement as CBOR. */
        attStmt: Uint8Array;
        /** CBOR {fmt, attStmt, authData}, the form dyna:webauthn verifyRegistration takes. */
        attestationObject: Uint8Array;
        credentialId: Uint8Array;
        /** COSE_Key bytes. */
        publicKey: Uint8Array;
        algorithm: number;
        aaguid: string;
        extensions?: MakeCredentialExtensionOutputs;
    }

    export interface GetAssertionExtensions {
        hmacSecret?: { salt1: Uint8Array; salt2?: Uint8Array };
    }

    export interface GetAssertionOptions extends AuthOptions {
        rpId: string;
        clientDataHash: Uint8Array;
        /** Credential ids, at most 64; without it the key offers its discoverable credentials for rpId. */
        allowList?: Uint8Array[];
        /** false asks for a silent assertion (no touch); default true. */
        userPresence?: boolean;
        extensions?: GetAssertionExtensions;
    }

    export interface Assertion extends AuthFlags {
        credentialId: Uint8Array;
        authData: Uint8Array;
        /** Over authData || clientDataHash. */
        signature: Uint8Array;
        user?: { id: Uint8Array; name?: string; displayName?: string };
        userSelected?: boolean;
        extensions?: { hmacSecret?: Uint8Array };
    }

    export interface PinRetries {
        retries: number;
        powerCycleRequired?: boolean;
    }

    export interface UvRetries {
        retries: number;
    }

    export interface CredentialMetadata {
        existing: number;
        remaining: number;
    }

    export interface DiscoverableCredential {
        rpIdHash: Uint8Array;
        rpId?: string;
        rpName?: string;
        credentialId: Uint8Array;
        publicKey: Uint8Array;
        algorithm: number;
        user: { id: Uint8Array; name?: string; displayName?: string };
        credProtect?: number;
    }

    /** One call at a time per object (a second rejects with code "BUSY"). Errors are FidoError with a `code`: a CTAP
     *  status name ("PIN_INVALID", "NO_CREDENTIALS", ...), "TIMEOUT", "CANCELLED", "TRANSPORT", "PROTOCOL", ... */
    export class Authenticator implements DynResource {
        constructor(pathOrTransport: string | Transport);
        getInfo(options?: Options): Promise<Info>;
        makeCredential(options: MakeCredentialOptions): Promise<Credential>;
        getAssertion(options: GetAssertionOptions): Promise<Assertion[]>;
        getPinRetries(options?: Options): Promise<PinRetries>;
        getUvRetries(options?: Options): Promise<UvRetries>;
        setPIN(newPin: string | Uint8Array, options?: Options): Promise<void>;
        changePIN(currentPin: string | Uint8Array, newPin: string | Uint8Array, options?: Options): Promise<void>;
        getCredentialMetadata(options?: AuthOptions): Promise<CredentialMetadata>;
        enumerateCredentials(options?: AuthOptions): Promise<DiscoverableCredential[]>;
        deleteCredential(credentialId: Uint8Array, options?: AuthOptions): Promise<void>;
        /** Aborts the running call (CTAPHID_CANCEL); it rejects with code "CANCELLED". */
        cancel(): void;
        /** Cancels the running call and releases the object. */
        close(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
        /** Same as close(). */
        dispose(): void;
        readonly closed: boolean;
    }
}
