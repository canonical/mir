(how-to-release-a-new-mir-version)=

# How to release a new Mir version

## Versions 2.26 and later

Mir releases are now driven by two GitHub Actions workflows:

- [`Start Release`](https://github.com/canonical/mir/blob/main/.github/workflows/start-release.yml)
- [`Finalize Release`](https://github.com/canonical/mir/blob/main/.github/workflows/finalize-release.yml)

This guide explains when to run each workflow and what to verify around them.

### Embargoed security remediations

If releasing an embargoed security fix,
perform this in a dedicated private repository before merging into `main` and making the GitHub release once the embargo lifts.

### Start a release candidate

Run the [Start Release](https://github.com/canonical/mir/actions/workflows/start-release.yml) workflow from GitHub Actions:

- `version` (required): the target release version (for example, `2.26.1`)
- `sha` (optional): commit-ish to release, defaults to the selected ref tip (this can also be a tag for which a patch release is being prepared)

This workflow prepares the release candidate across git, packaging and GitHub.
If the new release is started from `main` without a custom `sha`, the next development release will also be bootstrapped on `main`.

Each minor series has one release notes page, `doc/sphinx/release-notes/X.Y.md`, listed in `doc/sphinx/release-notes/index.md`.
Start Release marks the `X.Y` page and its index entry as a release candidate, and fails if either is missing.
When it bootstraps the next development release, it also creates the page and index entry for that series on `main`,
so the page for a release already exists by the time you start it. Do not create these pages by hand.

After it completes, verify:

1. A `release/X.Y` branch exists and contains the RC changes.
1. A `vX.Y.Z-rc` tag exists.
1. The release PR was created when run from `main`, with a comment containing the GitHub-generated release notes.

For a new minor series, publish the `release/X.Y` documentation on Read the Docs.
The release notes index on `main` links to the series page in the `X.Y` documentation version,
but Read the Docs does not activate new branches automatically:

1. In the Mir project on Read the Docs, open the **Versions** list.
1. Edit the `release/X.Y` version, select **Active**, set its slug to `X.Y`, and save. This starts a build.
1. When the build finishes, open the published documentation for `main`
   and check that the `Mir X.Y` link in the release notes index opens the series page.

For a patch release, the `X.Y` version is already active and rebuilds on every push to `release/X.Y`.

The release PR should have minimal changes on top of `main`,
but if bugs or features are deemed to fit the release, they can be cherry-picked into the release branch.

Then run the release testing in [](how-to-test-mir-for-a-release).

### Prepare the release notes

Edit the release's section in `doc/sphinx/release-notes/X.Y.md` and the corresponding `debian/changelog` entry on the release branch.
The `refine-release-notes` skill can be used to prepare both using the GitHub-generated release notes comment and the git history and diff since the last release.
`Finalize Release` uses the documentation section for the GitHub release body and the Debian entry for the RPM changelog.

### Cherry-pick any needed changes

Use `git cherry-pick --mainline 1 <ref>` to commit any changes to the release branch.

### Finalize the release

After RC testing passes, run [Finalize Release](https://github.com/canonical/mir/actions/workflows/finalize-release.yml):

- `release_branch` (required): release branch name, for example `release/2.26`

This workflow finalizes the release across git, packaging and GitHub, creating the GitHub release for `vX.Y.Z`.

After it completes, verify:

1. Tag `vX.Y.Z` exists on the release branch tip.
1. The GitHub release is published.
1. The GitHub release body matches the documentation section plus the Full Changelog link, and the RPM changelog matches the Debian entry.

### Merge the release branch into `main`

The release PR always conflicts with `main` in `debian/changelog`, `rpm/mir.spec` and `doc/sphinx/release-notes/index.md`,
because both branches add entries at the top of these files.
The repository's merge driver (`tools/merge_release_entries.py`, registered in `.gitattributes`) resolves these conflicts,
but GitHub doesn't run custom merge drivers, and `main` only accepts changes through the merge queue.
Merge the release tag into a new branch from `main` locally, then land that branch through the merge queue:

```sh
git config --local include.path ../.gitconfig  # enable the merge driver
git fetch --tags origin
git switch --create merge-vX.Y.Z origin/main
git merge --no-ff vX.Y.Z
```

1. Resolve any conflicts the merge driver leaves, and commit the merge.
1. Push `merge-vX.Y.Z` and open a pull request into `main`.
1. Add the pull request to the merge queue.
   GitHub marks the release PR as merged once its commits reach `main`.

Don't resolve the conflicts on `release/X.Y` instead, including with GitHub's **Update branch** button or web conflict editor.
That merges `main` into `release/X.Y`, which puts the next series' development changes on the branch used for `X.Y.Z` patch releases,
and every push to `release/X.Y` uploads a new build to `ppa:mir-team/rc`.

After the merge, verify that the release packages are published in `ppa:mir-team/release` for each target Ubuntu series
and that the final release notes appear on Read the Docs.
Automatic promotion runs when the push to `main` changes `debian/changelog` and brings `vX.Y.Z` into `main` outside its first parent,
which both a direct merge and a `merge-vX.Y.Z` recovery branch satisfy.

If automatic promotion did not happen, first re-run the failed `PPA Upload merges` job while the tip of `main` is still the release merge.
If that does not copy the packages, promote them manually:

1. On the [`ppa:mir-team/rc` copy packages page](https://launchpad.net/~mir-team/+archive/ubuntu/rc/+copy-packages),
   select the final `X.Y.Z` packages for each target Ubuntu series.
1. Choose `ppa:mir-team/release` as the destination, keep the same Ubuntu series, and select **Copy existing binaries**.

### Back out a release

If a release is wrong or incomplete, didn't reach `main` and the team decides to abandon it, remove it entirely before starting again.
This is a destructive cleanup step: remove the release tags from Git and the release from GitHub, and remove references to it from packaging so the repository no longer points at a non-existent or invalid release.

1. Delete the temporary branch and any tags that were created for the release:

   ```sh
   git checkout main
   git tag -d vX.Y.Z vX.Y.Z-rc
   git push origin --delete vX.Y.Z
   git push origin --delete vX.Y.Z-rc

   # If this was a new MAJOR.MINOR series
   git branch -D release/X.Y
   git push origin --delete release/X.Y
   ```

1. Delete any corresponding GitHub release from the repository's Releases page.
   This removes the published release entry and keeps the repository history aligned with the deleted tags and branch.

1. The automated release workflows update {ref}`release-notes`, including the per-series page and landing index.
   If abandoning a release, remove its entry and references to the abandoned version from both.

1. Update `debian/control` and `rpm/mir.spec` to remove references to the removed release.

After the removal is complete, start a new release with a higher patch number within the series, or a higher minor number for a new series.

## Versions before 2.26

Before these workflows were introduced, releases were performed manually.
At a high level, the manual process mirrored what the workflows now automate:

1. Create/update `release/X.Y` from the last patch release on the series.
1. Update {ref}`release-notes`, `CMakeLists.txt`, `debian/changelog` and `rpm/mir.spec` to the target release.
1. Commit any appropriate changes to the release branch and
   - push to the origin
   - or if it's an embargoed change:
     - push to the dedicated repository
     - modify `tools/ppa-upload.sh` to point at the dedicated PPA rather than `~mir-team/rc`
     - run `RELEASE=XX.YY tools/ppa-upload.sh` to upload to the relevant PPA
1. If not embargoed, open a Pull Request into `main`.
1. Run release testing and collect sign-off.
1. Commit, sign, and tag `vX.Y.Z`; push to the appropriate targets as above.
1. If not embargoed, or once that's lifted:
   1. Merge the release branch into `main`.
   1. Publish the GitHub release.
