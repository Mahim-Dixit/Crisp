# Release Process

## Before tagging

1. Update the project version in `CMakeLists.txt` and `web/package.json`.
2. Update `CHANGELOG.md` and `CITATION.cff`.
3. Review protocol compatibility and persistence-format compatibility.
4. Run the Release build and complete CTest suite from a clean build directory.
5. Run cross-client integration tests and browser codec tests.
6. Run ASan/UBSan; add fuzz, race, and platform checks when relevant.
7. Verify that the React production build succeeds from a clean dependency install.
8. Review the source archive for credentials, local data, build outputs, and generated files.
9. Verify license, dependency licenses, and release notes.

## Tag and publish

Create an annotated, signed tag where signing keys are available:

```bash
git switch main
git pull --ff-only
git tag -s vX.Y.Z -m "CRISP X.Y.Z"
git push origin main --follow-tags
```

If signed tags are not configured, use an annotated tag and document the release
process used. Build release artifacts from the tagged commit, generate SHA-256
checksums, and attach the source archive and platform-specific binaries to the
GitHub Release. Do not describe an artifact as tested on a platform unless its
build and tests ran on that platform.

## Versioning

CRISP uses semantic-versioning intent:

- **MAJOR:** incompatible public API, protocol, or persisted-format changes.
- **MINOR:** backwards-compatible functionality.
- **PATCH:** backwards-compatible fixes and maintenance.

Because protocol and persistence compatibility are critical, any exception
must be explicitly documented in the changelog and migration notes.
