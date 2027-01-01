# Release Media

## What it is for

Versioned Ceus releases (`vX.Y.Z`) list only what players download:

- `Ceus-X.Y.Z-win64.zip`
- `Ceus-X.Y.Z-linux-x86_64.AppImage`
- `Ceus-X.Y.Z-linux-x86_64.tar.gz`
- `SHA256SUMS.txt`

Pictures and videos shown in release notes (on GitHub and in Dittobyte Launcher) live on a single permanent GitHub release named **Media** (`media` tag):

- Marked as a **prerelease** and **never** marked as Latest, so updaters and Dittobyte Launcher keep picking the newest Ceus version.
- Its description states that it holds pictures and videos for Ceus release notes and pull request previews, and that there is nothing there to install.

## File naming

Include the Ceus version and a short descriptive slug in every release-note media filename:

```text
Ceus-X.Y.Z-<slug>.jpg
Ceus-X.Y.Z-<slug>.mp4
```

Examples:

- `Ceus-0.32.0-water.jpg`
- `Ceus-0.32.0-water.mp4`
- `Ceus-0.32.0-trees-fieldlands.jpg`

## Linking in `CHANGELOG.md` and launcher release notes

Upload the media files to the `media` release **before** tagging or publishing the Ceus release so every link works as soon as the release goes public:

```bash
gh release upload media Ceus-0.32.0-water.jpg Ceus-0.32.0-water.mp4 --repo Dittobyte/Ceus
```

Then link to them from `CHANGELOG.md` (and from Dittobyte Launcher's release notes) using `releases/download/media/<filename>`:

```markdown
![Original and painted water side by side](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.jpg)

**[Watch the video: water before and after](https://github.com/Dittobyte/Ceus/releases/download/media/Ceus-0.32.0-water.mp4)**
```

## Rules

- **Append-only:** never overwrite (`--clobber`) or delete a file that published release notes link to. If you capture an updated shot, upload it under a new filename.
- **0.31.0 and older stay untouched:** older releases keep their existing assets because their release notes and Dittobyte Launcher notes already link to them.
- **Game files and art stay in normal downloads:** never store runtime files or game assets on the `media` release. A shared file that changes later could break older versions.

## Release verification

`tools/ceus/release-notes.sh` automatically pipes the generated release notes into `tools/ceus/check-release-media.py` before printing them. Every `releases/download/media/<filename>` URL in the target version's notes is checked against the `media` release (via `gh release view media --json assets`, with GitHub API and HTTP `HEAD` fallbacks). If any linked file is missing, the script exits non-zero and prints the exact missing filename(s), stopping `.github/workflows/build-all.yml` before the release is published.

### Working examples

Generate and verify release notes for the current `CEUS_VERSION`:

```bash
bash tools/ceus/release-notes.sh
```

Verify a specific version against a local asset list (offline):

```bash
gh release view media --repo Dittobyte/Ceus --json assets > media-assets.json
bash tools/ceus/release-notes.sh 0.32.0 --media-assets-json media-assets.json
```

Run the checker directly on a markdown file:

```bash
python tools/ceus/check-release-media.py --verbose notes.md
```

Explicitly bypass the media check during local drafting:

```bash
bash tools/ceus/release-notes.sh --skip-media-check
```

Run the unit tests:

```bash
python tools/test_release_media.py
```
