# Release notes

One file per release, named after its tag (`v0.1.2.md`). Pushing a `v*` tag runs
`.github/workflows/release.yml`. That workflow builds and packages the launcher on Windows,
publishes the GitHub release with that file as its notes, and updates the download page on
gh-pages. The tag must match `version` in `launcher/Cargo.toml`.
