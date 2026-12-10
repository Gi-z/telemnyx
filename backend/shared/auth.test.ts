import { readFileSync } from "node:fs";
import { join } from "node:path";
import { expect, test } from "vitest";
import { sign_body, verify_signature } from "./auth";

const VECTOR_PATH = join(__dirname, "..", "..", "schema", "fixtures", "hmac", "vector-1.json");
const VECTOR = JSON.parse(readFileSync(VECTOR_PATH, "utf8"));
const BODY = new TextEncoder().encode(VECTOR.body);

test("the shared vector verifies (same bytes as the firmware signs)", async () => {
    expect(await verify_signature(VECTOR.key_hex, BODY, VECTOR.signature)).toBe(true);
    expect(await sign_body(VECTOR.key_hex, BODY)).toBe(VECTOR.signature);
});

test("one changed body byte fails", async () => {
    const tampered = new TextEncoder().encode(VECTOR.body.replace("4.62", "4.63"));
    expect(await verify_signature(VECTOR.key_hex, tampered, VECTOR.signature)).toBe(false);
});

test("wrong key fails", async () => {
    const other_key = "ff" + VECTOR.key_hex.substring(2);
    expect(await verify_signature(other_key, BODY, VECTOR.signature)).toBe(false);
});

test("malformed signature or key fails without throwing", async () => {
    expect(await verify_signature(VECTOR.key_hex, BODY, "")).toBe(false);
    const upper = VECTOR.signature.toUpperCase();
    expect(await verify_signature(VECTOR.key_hex, BODY, upper)).toBe(false);
    expect(await verify_signature(VECTOR.key_hex, BODY, VECTOR.signature + "00")).toBe(false);
    expect(await verify_signature("abc", BODY, VECTOR.signature)).toBe(false);
});
