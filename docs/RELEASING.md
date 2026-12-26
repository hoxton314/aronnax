# Releasing

Releases are built by `.github/workflows/release.yml` when a `v*` tag is pushed. The output is a
source tarball on the GitHub release and the [`aronnax`](https://aur.archlinux.org/packages/aronnax)
AUR package, which builds that tarball. Nothing is published before a manual approval.

Aronnax has its own version (`version` in `meson.build`), independent of the Nemo version it is
based on.

## Cutting a release

1. Bump `version` in the `project()` line of `meson.build` and merge that to `master`.
2. Tag and push:
   ```sh
   git tag v0.2.0 && git push origin v0.2.0
   ```
3. The **draft** job checks that the tag matches `meson.build` and creates a **draft** GitHub
   release. Then the **linux** job runs on Arch Linux:
   - It installs the PKGBUILD's dependencies.
   - It stages `aronnax-<ver>.tar.gz` (`git archive` of the tag).
   - It renders the AUR `PKGBUILD` with the real sha256 and `.SRCINFO`.
   - It **builds the package with makepkg** and checks it has the key files and nothing that
     collides with the `nemo` package.

   The **upload** job then puts the tarball into the draft release.
4. Check the draft release, then open the workflow run in *Actions*. The **publish** job waits
   for approval of the `aur` environment, so click **Review deployments → Approve**. It then:
   - publishes the GitHub release
   - verifies the public tarball against the PKGBUILD checksum
   - pushes `PKGBUILD` and `.SRCINFO` to the AUR

If the build fails, fix it, delete the tag and draft release, and tag again. Nothing reaches
the AUR or the public release page before the approval.

## Pre-releases

A version with a suffix (`0.2.0-beta.1`, `0.2.0-rc.2`) goes through the same steps, so set
`meson.build` to it and push the tag `v0.2.0-beta.1`. The workflow then:

- marks the GitHub release as a **pre-release** and does not make it the latest;
- uploads the source tarball as usual;
- skips the AUR package (makepkg does not allow `-` in `pkgver`, and AUR users should only get
  stable releases).

The publish job still waits for the `aur` approval before the pre-release becomes public.

## One-time setup

- Environment `aur` (Settings → Environments) with **Required reviewers** set to the
  maintainer and a deployment rule allowing only `v*` tags. Without the protection rule the
  publish job would run without waiting.
- AUR credentials as **secrets of the `aur` environment**, so only the approved job can read
  them (the same values as openmasterhub's):
  ```sh
  gh secret set AUR_USERNAME        --env aur -R hoxton314/aronnax
  gh secret set AUR_EMAIL           --env aur -R hoxton314/aronnax
  gh secret set AUR_SSH_PRIVATE_KEY --env aur -R hoxton314/aronnax < ~/.ssh/aur
  ```
  The key's public half must be registered in the AUR account. The first push creates the
  `aronnax` package.

## Testing the packaging locally (Arch)

```sh
sudo .github/scripts/install-deps.sh && sudo pacman -Fy
git commit ...                                   # stage-release.sh archives HEAD
.github/scripts/stage-release.sh 0.1.0 /tmp/release
.github/scripts/test-pkgbuild.sh /tmp/release 0.1.0
```

## Merging upstream Nemo

`upstream` is linuxmint/nemo (push disabled). `git fetch upstream && git merge upstream/master`;
the usual conflicts are the `project()` version line in `meson.build` (keep Aronnax's) and the
files rewritten for Aronnax (`data/meson.build`, `libnemo-private/org.aronnax.gschema.xml`; git
usually follows the schema rename, otherwise port the change by hand). New user-visible `nemo`
names (binaries, data dirs, D-Bus names, schema ids) must be renamed too; CI fails if anything
installed collides with the nemo package. `debian/` and the Linux Mint CI are not used; `debian/` is left untouched so
upstream changes merge cleanly.
