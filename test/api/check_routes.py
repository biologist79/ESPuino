#!/usr/bin/env python3
"""Compares the HTTP routes registered in src/Web.cpp with REST-API.yaml.

Fails if a route exists on only one side, so an endpoint can't be added,
renamed or removed without its documentation. Only paths and methods are
compared, not parameters or fields.

Run from anywhere: python3 test/api/check_routes.py (needs PyYAML)
"""

import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src" / "Web.cpp"
SPEC = ROOT / "REST-API.yaml"

# Routes that aren't part of the API and don't belong in the spec.
NOT_DOCUMENTED = {
    ("GET", "/"),  # the web interface itself
    ("GET", "/favicon.ico"),
}
# Documented routes that Web.cpp maps to another one with addRewrite().
REWRITES = {
    ("GET", "/rfid/ids-only"),
}

HTTP_METHODS = {"get", "post", "put", "patch", "delete"}


def routes_in_code():
    source = SOURCE.read_text(encoding="utf-8")
    source = re.sub(r"^\s*//.*$", "", source, flags=re.M)  # commented-out routes don't count
    routes = {(m[2], m[1]) for m in re.finditer(r'\.on\(\s*"([^"]+)"\s*,\s*HTTP_(\w+)', source)}
    # JSON handlers are registered without a method; the web interface uses POST.
    routes |= {("POST", m[1]) for m in re.finditer(r'AsyncCallbackJsonWebHandler\(\s*"([^"]+)"', source)}
    return routes


def routes_in_spec():
    paths = yaml.safe_load(SPEC.read_text(encoding="utf-8"))["paths"]
    return {(method.upper(), path) for path, item in paths.items() for method in item if method in HTTP_METHODS}


def main():
    code, spec = routes_in_code(), routes_in_spec()
    if not code or not spec:
        print("No routes found - does this script still match the way Web.cpp registers them?")
        return 1

    undocumented = code - spec - NOT_DOCUMENTED
    unknown = spec - code - REWRITES
    for method, path in sorted(undocumented, key=lambda r: r[::-1]):
        print(f"In Web.cpp, but missing in REST-API.yaml: {method} {path}")
    for method, path in sorted(unknown, key=lambda r: r[::-1]):
        print(f"In REST-API.yaml, but missing in Web.cpp: {method} {path}")
    if undocumented or unknown:
        return 1

    print(f"{len(code)} routes in Web.cpp, {len(spec)} in REST-API.yaml: consistent")
    return 0


if __name__ == "__main__":
    sys.exit(main())
