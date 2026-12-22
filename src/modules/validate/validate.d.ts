/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:validate
/** dyna:validate — boolean predicates for common formats: email, URL, UUID, IP, credit card, IBAN, JWT shape, base64, hex, JSON, MIME, RFC 3339, strong passwords. isJWT throws TypeError for NUL in an alg. */
declare module "dyna:validate" {
    /** ASCII letters only. */
    function isAlpha(text: string): boolean;
    /** ASCII letters and digits. */
    function isAlphanumeric(text: string): boolean;
    /** Non-empty text whose every byte is below 0x80; isAscii("") is false. */
    function isAscii(text: string): boolean;
    /** The practical email grammar; quoted strings and comments are refused. */
    function isEmail(text: string): boolean;
    /** Luhn check digit over 12..19 digits. */
    function isCreditCard(text: string): boolean;
    /** Country-length check plus mod-97 over the rearranged digits. */
    function isIBAN(text: string): boolean;
    /** RFC 1035 label grammar; an IP literal is not a domain. */
    function isDomain(text: string): boolean;
    /** The dyna:url constructor accepts it, with a non-empty host for special schemes. */
    function isURL(text: string): boolean;
    /** Lowercase letters, digits, single hyphens; at most 64 chars. */
    function isSlug(text: string): boolean;
    /** The RFC 4122 canonical 8-4-4-4-12 form only. */
    function isUUID(text: string): boolean;
    /** JWS Compact Serialization with a JSON header naming an alg; opts.algs (array) also requires that alg in the list.
     *  Unknown opts keys or a non-object opts throw TypeError; a throwing opts.algs read or length is rethrown. */
    function isJWT(text: string, opts?: { algs?: string[] }): boolean;
    /** The dyna:semver parser accepts it. */
    function isSemver(text: string): boolean;
    /** ITU-T E.164: optional `+`, 8..15 digits. */
    function isE164(text: string): boolean;
    /** Strict dotted-quad: four decimal octets 0..255, no leading zeros, no whitespace. */
    function isIPv4(text: string): boolean;
    /** RFC 4291 text grammar incl. `::` compression (once) and an embedded IPv4 tail; no zone ids. */
    function isIPv6(text: string): boolean;
    /** isIPv4 or isIPv6. */
    function isIP(text: string): boolean;
    /** Decimal 0..65535, no sign, no leading zeros; "0" is allowed (a kernel-assigned port). */
    function isPort(text: string): boolean;
    /** RFC 4648 canonical base64: `+/` alphabet, proper padding, zero pad bits. */
    function isBase64(text: string): boolean;
    /** RFC 4648 sec.5 base64url: the `-_` alphabet, unpadded and canonical (zero pad bits). */
    function isBase64Url(text: string): boolean;
    /** An even-length run of hex digits -- the shape a byte string must have. */
    function isHex(text: string): boolean;
    /** `#RGB`, `#RRGGBB` or `#RRGGBBAA`; the `#` is required. */
    function isHexColor(text: string): boolean;
    /** JSON.parse accepts it (any JSON value; input cap 4096 bytes). */
    function isJSON(text: string): boolean;
    /** RFC 6838 simplified: token type/subtype, optional `; name=value` parameters. */
    function isMimeType(text: string): boolean;
    /** Full RFC 3339 date-time: `T` separator, `Z` or `+/-HH:MM` offset; the leap second `:60` is allowed. */
    function isRFC3339(text: string): boolean;
    /** Strict ISO calendar date YYYY-MM-DD with real month/day validation (leap years included). */
    function isDateString(text: string): boolean;
    /** Optional sign, digits, at most one decimal point; exponent notation is refused. */
    function isNumeric(text: string): boolean;
    /** Printable ASCII with class minimums; defaults 8/1/1/1/1; symbols are printable non-alphanumeric ASCII. */
    function isStrongPassword(text: string, opts?: {
        minLength?: number;
        minLower?: number;
        minUpper?: number;
        minDigits?: number;
        minSymbols?: number;
    }): boolean;
}
