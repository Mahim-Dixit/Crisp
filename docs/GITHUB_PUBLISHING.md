# Publishing CRISP to GitHub

This repository is prepared locally. It is not published to a remote hosting
service by this package step.

## Suggested repository metadata

- **Repository name:** `crisp` (or `crisp-runtime` if the short name is taken)
- **Visibility:** Public
- **Description:** Shared C++ object runtime with React and native C++ clients
- **Website:** leave blank until project documentation is hosted
- **Topics:** `cpp`, `cplusplus`, `react`, `typescript`, `object-store`,
  `binary-protocol`, `http`, `shared-state`, `remote-objects`, `cpp-server`
- **License:** MIT
- **Default branch:** `main`

## Create the empty remote repository

Create a new **empty** public repository on GitHub. Do not initialize it with a
README, license, or `.gitignore`, because those files are already in this repo.

Before announcing it publicly:

1. Verify the MIT license and contributor copyright attribution are correct.
2. Replace the generic initial Git commit identity if desired (see below).
3. Enable private vulnerability reporting in **Settings → Security → Code
   security and analysis** and verify maintainers can receive reports.
4. Configure branch protection/rulesets for `main`, requiring CI checks and
   review before merging.
5. Enable GitHub Discussions only if maintainers intend to support community
   questions there.
6. Review `.github/ISSUE_TEMPLATE/config.yml` and `SECURITY.md` after the remote
   repository exists.

## Push this local repository

From the repository root, add your own remote URL and push the existing branch
and release tag:

```bash
git remote add origin https://github.com/OWNER/crisp.git
git push -u origin main
git push origin v0.5.0
```

Replace `OWNER` with the GitHub account or organization that owns the repository.
Use SSH instead if that is how your Git credentials are configured.

## Change the initial commit identity

The prepared initial import commit uses a generic project-maintainer identity,
not a personal identity. Before publishing, you may replace it with your own
identity:

```bash
git config user.name "Your Name"
git config user.email "your-verified-email@example.com"
git commit --amend --reset-author --no-edit
git tag -f -a v0.5.0 -m "CRISP 0.5.0"
```

If you amend the initial commit, the tag is moved too. Do this before the first
push, not after other people have based work on the published history.

## Verify after publishing

- Confirm the repository is public and cloneable in a private/incognito session.
- Confirm the `v0.5.0` tag points to the intended commit.
- Confirm GitHub Actions runs all native, integration, sanitizer, and frontend
  jobs successfully.
- Confirm private vulnerability reporting is available.
- Create a GitHub Release for `v0.5.0` and attach the source archive and its
  SHA-256 checksum.
- Do not claim a frontend, Docker, Windows, or other platform build passed until
  that job has completed successfully on its target environment.
