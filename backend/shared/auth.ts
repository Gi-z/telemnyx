// Request signatures: HMAC-SHA256 over the raw body bytes, lowercase hex in X-Signature, with the
// key chosen by X-Key-Id (handoff 6.1 step 3). Same as the firmware's sign_body();
// schema/fixtures/hmac/vector-1.json checks both.
//
// Uses WebCrypto (crypto.subtle), which the Edge runtime and Node both have. subtle.verify
// compares in constant time, so a wrong signature takes as long to reject as a nearly right one.

export const SIGNATURE_HEX_LEN = 64;
export const KEY_HEX_LEN = 64; // 32-byte keys, as gen_nvs.py makes them

const HEX = /^[0-9a-f]*$/;

// bytes from lowercase hex of the given length, or null.
export function hex_to_bytes(hex: string, expected_len: number): Uint8Array<ArrayBuffer> | null {
    if (hex.length !== expected_len || !HEX.test(hex)) {
        return null;
    }
    const bytes = new Uint8Array(hex.length / 2);
    for (let i = 0; i < bytes.length; i++) {
        bytes[i] = parseInt(hex.substring(i * 2, i * 2 + 2), 16);
    }
    return bytes;
}

// true only if signature_hex is the HMAC of body under key_hex. false for any malformed input.
export async function verify_signature(
    key_hex: string,
    body: Uint8Array<ArrayBuffer>,
    signature_hex: string
): Promise<boolean> {
    const key_bytes = hex_to_bytes(key_hex, KEY_HEX_LEN);
    const signature = hex_to_bytes(signature_hex, SIGNATURE_HEX_LEN);
    if (key_bytes === null || signature === null) {
        return false;
    }

    const key = await crypto.subtle.importKey(
        "raw",
        key_bytes,
        { name: "HMAC", hash: "SHA-256" },
        false,
        ["verify"]
    );
    return crypto.subtle.verify("HMAC", key, signature, body);
}

// the signature as the firmware makes it. for the simulator-style tests and tools.
export async function sign_body(key_hex: string, body: Uint8Array<ArrayBuffer>): Promise<string> {
    const key_bytes = hex_to_bytes(key_hex, KEY_HEX_LEN);
    if (key_bytes === null) {
        throw new Error("key must be 64 lowercase hex chars");
    }
    const key = await crypto.subtle.importKey(
        "raw",
        key_bytes,
        { name: "HMAC", hash: "SHA-256" },
        false,
        ["sign"]
    );
    const mac = new Uint8Array(await crypto.subtle.sign("HMAC", key, body));
    return Array.from(mac, (b) => b.toString(16).padStart(2, "0")).join("");
}
