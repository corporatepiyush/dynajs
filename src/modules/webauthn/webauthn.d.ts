/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:webauthn
/** dyna:webauthn — WebAuthn Level 3 relying party: ceremony verification, attestation (none, packed, tpm, android-key, apple, fido-u2f), COSE keys ES256/384/512, EdDSA, RS*, PS*, ML-DSA.
 *  Owner decision: classical signatures (ECDSA, RSA, Ed25519) are allowed in this module only. CBOR, JSON, X.509 and signature work runs on the pool (inline with --io-threads 0); inputs are copied first. */
declare module "dyna:webauthn" {
    /** COSE algorithm ids: -7 ES256, -35 ES384, -36 ES512, -8 EdDSA, -257/-258/-259 RS256/384/512, -37/-38/-39 PS256/384/512, -48/-49/-50 ML-DSA-44/65/87; -65535 RS1 only inside tpm attestation. */
    type COSEAlgorithm = number;
    /** Options shared by both ceremonies; unknown keys throw TypeError, bad values RangeError, byte inputs are copied (at most 64 origins, 32 algorithms). */
    interface CeremonyOptions {
        /** The challenge you issued, 16..1024 bytes; compared with clientDataJSON.challenge (base64url, exact). */
        challenge: ByteSource;
        /** Expected origin(s): https://host[:port], http://localhost, android:apk-key-hash:<b64url>; exact string match, default ports are rejected. */
        origin: string | string[];
        /** Lowercase ASCII domain (no IP literal); sha-256 must equal rpIdHash. Each web origin must equal or sit under it unless relatedOrigins. */
        rpId: string;
        /** Allow origins outside rpId (WebAuthn related origin requests); default false. */
        relatedOrigins?: boolean;
        /** Accepted topOrigin values; needs allowCrossOrigin, otherwise a topOrigin in clientDataJSON fails (TOP_ORIGIN). */
        topOrigin?: string | string[];
        /** Accept crossOrigin: true; default false (CROSS_ORIGIN). */
        allowCrossOrigin?: boolean;
        /** "required" demands the UV flag (USER_VERIFICATION); default "preferred". */
        userVerification?: "required" | "preferred" | "discouraged";
        /** false accepts a missing UP flag (conditional mediation); default true (USER_PRESENCE). */
        userPresence?: boolean;
        /** Allowed credential algorithms; default every COSEAlgorithm except -65535. */
        algorithms?: COSEAlgorithm[];
        /** "required"/"forbidden" demand BE set/clear (BACKUP_STATE); BE=0 with BS=1 always fails. */
        backupEligible?: "required" | "forbidden";
        /** Epoch ms used for certificate validity; default now. */
        verifyAt?: number;
    }
    /** Registration options; roots are DER certificates and are used only when present for the credential's AAGUID (else `roots`): no network. */
    interface RegistrationOptions extends CeremonyOptions {
        /** Allowed fmt values; default all six. */
        formats?: ("none" | "packed" | "tpm" | "android-key" | "apple" | "fido-u2f")[];
        /** Trust anchors (at most 256 DER certs in total, 16 KiB each); a chain that does not reach them fails ATT_TRUST. */
        roots?: ByteSource[];
        /** Trust anchors per lowercase AAGUID text; overrides `roots` for that authenticator (an empty list distrusts it: ATT_TRUST). */
        rootsByAaguid?: Record<string, ByteSource[]>;
        /** Fail unless attestation is a chain to roots (none and self fail ATT_TRUST); default false. */
        requireTrustedAttestation?: boolean;
        /** android-key: only the teeEnforced list counts (ATT_CERT otherwise); default union with softwareEnforced. */
        requireHardwareKey?: boolean;
    }
    interface RegistrationResponse {
        /** At most 65536 bytes; strict JSON, duplicate type/challenge/origin/topOrigin/crossOrigin members are rejected. */
        clientDataJSON: ByteSource;
        /** At most 262144 bytes of CBOR (definite lengths, shortest ints, no duplicate map keys, depth <= 16). */
        attestationObject: ByteSource;
    }
    interface Attestation {
        /** "basic" covers Basic, AttCA and AnonCA (the chain cannot tell them apart). */
        type: "none" | "self" | "basic";
        /** true only when the chain verified against a supplied root. */
        trusted: boolean;
        /** Leaf first; empty for none and self. */
        x5c: Uint8Array[];
    }
    interface AuthenticatorFlags {
        /** Raw flags byte; reserved bits 1 and 5 set fail AUTH_DATA. */
        flags: number;
        userPresent: boolean;
        userVerified: boolean;
        backupEligible: boolean;
        backupState: boolean;
        /** Unsigned 32-bit counter. */
        signCount: number;
        /** Raw CBOR map of authenticator extension outputs (ED flag), undefined otherwise. */
        extensions?: Uint8Array;
    }
    interface RegistrationResult extends AuthenticatorFlags {
        fmt: string;
        /** 1..1023 bytes; uniqueness across users is the caller's check. */
        credentialId: Uint8Array;
        /** COSE_Key bytes as sent; store as is and pass back to verifyAuthentication. */
        publicKey: Uint8Array;
        algorithm: COSEAlgorithm;
        /** Lowercase hyphenated UUID. */
        aaguid: string;
        authenticatorData: Uint8Array;
        attestation: Attestation;
    }
    /** Verifies a registration (WebAuthn 7.1 steps 5-24); throws WebAuthnError with `code` on failure, TypeError/RangeError on bad arguments. */
    function verifyRegistration(response: RegistrationResponse, options: RegistrationOptions): RegistrationResult;
    interface AuthenticationOptions extends CeremonyOptions {
        credential: {
            /** The stored COSE_Key (at most 4096 bytes). */
            publicKey: ByteSource;
            /** Stored counter 0..2^32-1; default 0. */
            signCount?: number;
            /** Stored BE flag; a different BE in the assertion fails BACKUP_STATE. */
            backupEligible?: boolean;
        };
        /** Report a non-increasing counter (both non-zero or stored non-zero) in signCountRegression instead of throwing SIGN_COUNT; default false. */
        allowSignCountRegression?: boolean;
    }
    interface AuthenticationResponse {
        clientDataJSON: ByteSource;
        /** At most 65536 bytes; the AT flag is rejected. */
        authenticatorData: ByteSource;
        /** At most 8192 bytes; ECDSA in ASN.1 DER. */
        signature: ByteSource;
        /** At most 64 bytes, validated and otherwise unused. */
        userHandle?: ByteSource | null;
    }
    interface AuthenticationResult extends AuthenticatorFlags {
        algorithm: COSEAlgorithm;
        /** true when the counter did not increase (clone signal); only reachable with allowSignCountRegression. */
        signCountRegression: boolean;
    }
    /** Verifies an assertion (7.2): clientData, rpIdHash, flags, signature over authData||SHA-256(clientDataJSON), then the counter; throws as verifyRegistration. */
    function verifyAuthentication(response: AuthenticationResponse, options: AuthenticationOptions): AuthenticationResult;
    /** CSPRNG challenge, length 16..1024 (default 32). */
    function generateChallenge(length?: number): Uint8Array;
    /** Parses authenticator data (<= 65536 bytes); attested credential data is read when the AT flag is set. */
    function parseAuthenticatorData(bytes: ByteSource): AuthenticatorFlags & { rpIdHash: Uint8Array; aaguid?: string; credentialId?: Uint8Array; publicKey?: Uint8Array };
    /** Parses clientDataJSON (<= 65536 bytes, UTF-8 BOM stripped); unknown members are skipped, depth <= 32. */
    function parseClientData(bytes: ByteSource): { type: string; challenge: string; origin: string; crossOrigin?: boolean; topOrigin?: string };
    /** Validates a COSE_Key (<= 4096 bytes; private members, short RSA below 2048 bits and wrong coordinate sizes are COSE_KEY errors) and returns it with its SubjectPublicKeyInfo DER. */
    function parseCOSEKey(bytes: ByteSource): { kty: number; alg: COSEAlgorithm; crv?: number; x?: Uint8Array; y?: Uint8Array; n?: Uint8Array; e?: Uint8Array; pub?: Uint8Array; spki: Uint8Array };
}
