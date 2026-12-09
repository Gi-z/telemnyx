#!/usr/bin/env python3
# Checks the wire schema against its fixtures: every fixtures/valid/*.json must pass and every
# fixtures/invalid/*.json must fail. Exits 1 if any fixture does the wrong thing.
#
#   pip install jsonschema==4.23.0
#   python schema/validate.py

import glob
import json
import os
import sys

import jsonschema

SCHEMA_DIR = os.path.dirname(os.path.abspath(__file__))


def main():
    with open(os.path.join(SCHEMA_DIR, "telemetry.v1.schema.json"), encoding="utf-8") as f:
        schema = json.load(f)
    jsonschema.Draft202012Validator.check_schema(schema)
    validator = jsonschema.Draft202012Validator(schema)

    failures = 0
    for path in sorted(glob.glob(os.path.join(SCHEMA_DIR, "fixtures", "valid", "*.json"))):
        with open(path, encoding="utf-8") as f:
            errors = list(validator.iter_errors(json.load(f)))
        name = os.path.relpath(path, SCHEMA_DIR)
        if errors:
            print(f"FAIL {name}: should be valid: {errors[0].message}")
            failures += 1
        else:
            print(f"ok   {name}")

    for path in sorted(glob.glob(os.path.join(SCHEMA_DIR, "fixtures", "invalid", "*.json"))):
        with open(path, encoding="utf-8") as f:
            errors = list(validator.iter_errors(json.load(f)))
        name = os.path.relpath(path, SCHEMA_DIR)
        if errors:
            print(f"ok   {name}: rejected: {errors[0].message}")
        else:
            print(f"FAIL {name}: should be rejected")
            failures += 1

    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
