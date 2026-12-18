"""Generate or verify the checked-in OpenAPI snapshot."""
import argparse
import json
from pathlib import Path

from geocloud_api import openapi_document


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="Fail if docs/openapi.json differs from the source definition")
    args = parser.parse_args()
    output = Path(__file__).resolve().parent.parent / "docs" / "openapi.json"
    expected = json.dumps(openapi_document(), ensure_ascii=False, indent=2) + "\n"
    if args.check:
        if not output.is_file() or output.read_text(encoding="utf-8") != expected:
            parser.exit(1, "OpenAPI snapshot is out of date. Run: python -B scripts/generate_openapi.py\n")
        print("OpenAPI snapshot matches the source definition.")
    else:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(expected, encoding="utf-8", newline="\n")
        print("Generated docs/openapi.json")


if __name__ == "__main__":
    main()
