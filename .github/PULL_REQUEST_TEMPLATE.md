## Summary

Describe the change and the user problem it solves.

## Change type

- [ ] Bug fix
- [ ] Feature
- [ ] Breaking protocol/API change
- [ ] Documentation
- [ ] Build / CI / maintenance

## Verification

- [ ] `cmake --build build --parallel`
- [ ] `ctest --test-dir build --output-on-failure`
- [ ] Relevant cross-runtime integration tests
- [ ] `cd web && npm run test:codec`
- [ ] `cd web && npm run build` (when frontend code changes)
- [ ] Sanitizer / fuzz / concurrency tests when relevant

## Compatibility and safety

- [ ] Protocol and schema compatibility considered and documented.
- [ ] Persistence/recovery behavior considered and tested.
- [ ] Authorization and tenant isolation preserved.
- [ ] No secrets, credentials, private data, or generated build artifacts added.
- [ ] Documentation and examples updated.
