# Open-Source Repository Preparation Validation

Prepared on 2026-12-29 from the CRISP 0.5.0 source archive.

## Repository checks

- The provided MIT license is retained.
- Contribution guidelines and required correctness invariants are retained.
- Added Code of Conduct, vulnerability-reporting policy, support guide, citation
  metadata, GitHub issue forms, pull-request template, Dependabot configuration,
  editor defaults, and release/publishing instructions.
- Build outputs, local data, environment files, logs, and journal files are
  excluded by `.gitignore`.
- `.env.example` files contain empty credential fields; no real credentials are
  required or included in the repository.

## Clean source validation

The source archive was extracted to a clean directory before the following
checks were run:

| Check | Result |
| --- | --- |
| CMake Release configure | Passed |
| C++20 Release build | Passed |
| CTest native/integration/browser codec targets | 3/3 passed |
| Basic HTTP lifecycle smoke test | Passed |
| React-protocol ↔ C++ SDK bidirectional smoke test | Passed |
| Typed cross-runtime smoke test | Passed |
| Browser binary codec and TS/TSX syntax test | Passed |

The full React dependency installation and production bundle were not run during
this repository-preparation pass because the required npm packages were not
installed in this environment. Docker and Windows/MSVC builds were not run.
The GitHub Actions workflow includes a frontend production build so it can be
verified on the hosted runner after the repository is published.

## Publication is a separate action

This work creates a local Git repository and portable Git bundle. It does not
create a remote GitHub repository, publish source publicly, or change any GitHub
account settings. Follow `GITHUB_PUBLISHING.md` to publish it under an account or
organization you control.
