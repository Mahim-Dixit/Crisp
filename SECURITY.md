# Security Policy

## Supported Versions

| Version | Security fixes |
| --- | --- |
| 0.5.x | Current development line |
| Older versions | Not currently guaranteed |

## Reporting a Vulnerability

Please do **not** report vulnerabilities in public issues, pull requests, or
community discussions.

When private vulnerability reporting is enabled for the hosted repository, use
GitHub's **Report a vulnerability** feature in the repository Security tab.
Include the affected version or commit, impact, reproduction steps, and any
suggested mitigation. Avoid including real credentials, production data, or
personal information in the report.

Before enabling public contributions, the repository owner must enable private
vulnerability reporting in the repository's GitHub security settings and verify
that maintainers receive the reports. If that feature is unavailable, publish a
working private security contact address here before announcing the repository.

## Response Expectations

The maintainers will acknowledge a report, assess severity and affected
versions, coordinate a fix, and agree on a disclosure timeline with the
reporter. Please allow maintainers reasonable time to investigate and prepare a
fix before public disclosure.

## Security-Critical Design Invariants

- Treat every network frame, credential, schema, path, and serialized value as
  untrusted input.
- Do not expose C++ pointers, object addresses, vtables, allocator state, or ABI
  layouts over the protocol.
- Keep authentication identity separate from client-supplied tenant metadata.
- Do not distribute tenant-wide write credentials in public browser assets.
- Do not run multiple server processes against the same data directory.
- Preserve revision checks, transaction idempotency, journal ordering, and
  strongly exception-safe mutation semantics.
- Report suspected credential disclosure immediately through a private channel.
