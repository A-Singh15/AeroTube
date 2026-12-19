## What this changes

<!-- What the user (or a developer) notices, and why. Link the issue: "Fixes #123". -->

## On each platform

- **Windows:**
- **Linux:**
- **macOS:** <!-- leave out if not relevant -->

## How I tested it

<!-- Which system, what you built and ran, what you saw. Also what you could not test. -->

## Checklist

- [ ] One topic, on top of the current `main`
- [ ] Builds, and the tests pass (`tools/run-linux-tests.sh` on Linux; the test programs on Windows)
- [ ] Tested with a sandbox profile (`AEROTUBE_DATA_DIR`), not my real one
- [ ] English-only UI check passes (`python3 tools/i18n_check.py --strict`)
- [ ] New network requests, dependencies or build / CI changes are described above (host, what is sent, when)
- [ ] docs/DEVELOPMENT.md updated where behaviour changed

See [CONTRIBUTING.md](https://github.com/A-Singh15/AeroTube/blob/main/CONTRIBUTING.md).
