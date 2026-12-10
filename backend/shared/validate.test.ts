import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { describe, expect, test } from "vitest";
import { check_reading } from "./validate";

const FIXTURES = join(__dirname, "..", "..", "schema", "fixtures");

function load(folder: string): [string, unknown][] {
    const dir = join(FIXTURES, folder);
    return readdirSync(dir)
        .filter((name) => name.endsWith(".json"))
        .map((name) => [name, JSON.parse(readFileSync(join(dir, name), "utf8"))]);
}

describe("schema fixtures", () => {
    test.each(load("valid"))("valid/%s passes", (_, reading) => {
        expect(check_reading(reading)).toBeNull();
    });

    test.each(load("invalid"))("invalid/%s fails", (_, reading) => {
        expect(check_reading(reading)).not.toBeNull();
    });
});

test("reasons name the field", () => {
    const valid = load("valid")[0][1] as Record<string, unknown>;
    expect(check_reading({ ...valid, temp_c: 120 })).toBe("temp_c out of range");
    expect(check_reading({ ...valid, cfg_ver: 0 })).toBe("cfg_ver out of range");
    expect(check_reading([valid])).toBe("not an object");
});
