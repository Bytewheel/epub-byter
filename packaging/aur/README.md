# AUR packaging

PKGBUILDs for the two AUR targets of [ByteWheel eReader](../../README.md):

- `epub-byter-git` — builds from `main` of [Bytewheel/epub-byter](https://github.com/Bytewheel/epub-byter)
- `epub-byter-bin` — installs the prebuilt Linux x86_64 tarball published by the
  `release` workflow (`.github/workflows/release.yml`) on every `v*` tag

Both are built **without MuPDF** (`-DBYTEWHEEL_ENABLE_MUPDF=OFF`), so they stay
MIT-licensed (see [LICENSE.md](../../LICENSE.md)).

## Publishing to the AUR

One-time setup: register an [AUR account](https://aur.archlinux.org/register/)
and upload an SSH public key.

```sh
# per package, first time:
git clone ssh://aur@aur.archlinux.org/epub-byter-git.git
cd epub-byter-git
cp /path/to/epub-byter/packaging/aur/epub-byter-git/{PKGBUILD,.SRCINFO} .
git checkout -b master   # AUR only accepts pushes to master
git add PKGBUILD .SRCINFO
git commit -m 'init'
git push origin master
```

Note: the AUR git server rejects pushes to any branch other than `master`
("pushing to a branch other than master is restricted"). If your clone
defaults to `main` (git >= 2.28 with `init.defaultBranch=main`), rename the
branch before pushing: `git branch -m main master`.

## Updating

- **`epub-byter-git`**: nothing to bump in this repo; on the AUR clone just
  re-copy `PKGBUILD`/`.SRCINFO` when they change here. `pkgver()` derives the
  version from `git describe` at build time.
- **`epub-byter-bin`**: after pushing a `v<version>` tag and letting the release
  workflow finish, update `pkgver` in `epub-byter-bin/PKGBUILD`, then refresh
  the checksum and `.SRCINFO`:

  ```sh
  ./refresh-bin-checksums.sh <version>
  ```

  and copy the updated files to the AUR clone.

`.SRCINFO` is normally regenerated with `makepkg --printsrcinfo` (on an Arch
machine). Keep it in sync with `PKGBUILD` — the AUR web interface reads
`.SRCINFO`, not `PKGBUILD`.
