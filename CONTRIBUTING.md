# Contributing

Thanks for taking a look. A few simple rules keep the repo tidy.

## Branches

- `dev` is for normal development.
- `main` is the release branch and is protected from force pushes and deletions.
- Release tags are created from `main`.

Please open pull requests against `dev`.

## Building

```bash
./install.sh
```

or manually:

```bash
cmake -S Module -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Quick binary checks:

```bash
./build/kittenware-ui --version
./build/kittenware-mcp --version
```

## Style

- Keep comments lowercase and readable.
- Keep shell scripts strict (`set -euo pipefail`).
- Do not add telemetry, external update downloads, or bundled binaries.
- Keep third-party license files updated if you add or remove vendored code.

## Security

See [SECURITY.md](SECURITY.md) for reporting security issues.
