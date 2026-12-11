# Git Backup Manager

GitBackupManager backs up repositories from Git hosting providers and the local file system to bare repositories on disk.
It runs a poll on startup and at regular intervals, mirrors branches and tags, and optionally fetches Git LFS objects.
It archives the old values of deleted branches and tags, non-fast-forward branch updates, and moved tags. Each poll
reports its result through the status sensor.

Put Git 2.38 or newer on the daemon's `PATH`. Put Git LFS on the same `PATH` if any backup has `Lfs` enabled.

## Configuration

At startup the daemon selects `GitBackupManagerConfig.yaml` if it exists in the daemon's directory. Otherwise it selects
`GitBackupManagerConfig.json`. It reloads the selected file on each poll. Restart the daemon to switch files. A file
that fails to load at startup stops the daemon from starting. A file that fails to validate, or that fails to load or is
removed after the daemon has started, leaves the last valid config in use, or the defaults without sources if there is
none yet; the daemon logs the error, and each poll reports it.

```json
{
	"BackupDirectory": "Repositories",
	"PollInterval": 3600,
	"MaxConcurrentRepositories": 4,
	"Configs":
	[
		{
			"Provider": "GitHub",
			"Authentication":
			{
				"App":
				{
					"AppID": "123456",
					"InstallationID": "78901234",
					"PrivateKeyFile": "GitHubApp.pem"
				}
			},
			"Organizations": ["Malterlib"],
			"ExcludeRepositoryWildcards": ["Malterlib/Experimental*"],
			"Lfs": true
		},
		{
			"Provider": "Local",
			"Paths": ["/opt/Source/Malterlib*", "/opt/Source/Unbroken/*"]
		}
	]
}
```

- `BackupDirectory` defaults to `Repositories`. Relative paths are resolved from the daemon's directory. The daemon sets
  mode 0700 on Unix, where access control entries can still apply. On Windows, a newly created directory inherits its
  parent's permissions. An existing directory keeps its ACL.
- `PollInterval` is the minimum time in seconds from the previous poll's start to the next scheduled poll's start.
  It defaults to 3600 and must be at least 60. The timer checks once a minute and skips checks while a poll is running
  or queued, so a long poll can delay the next scheduled start past the interval. `--backup-now` runs as soon as the
  poll queue allows. A changed interval takes effect after a poll loads it.
- `MaxConcurrentRepositories` limits how many repositories a poll backs up at once. It defaults to 4.
- Each hosted config names a `Provider`, its `Organizations` and an `Authentication` object. A GitHub App needs read access
  to repository contents. Relative `PrivateKeyFile` paths are resolved from the daemon's directory. See the supported
  [Git Policy Manager authentication methods](../GitPolicyManager/README.md#authentication).
- A config with `"Provider": "Local"` takes `Paths` in place of `Organizations` and `Authentication`. Paths can contain `*` and
  `?` in any component. Relative paths start from the daemon's directory. Each match must be the root of a working tree or a
  bare repository to be backed up. To include a nested repository, use a pattern that matches its own directory.
- `IncludeRepository`, `ExcludeRepository`, `IncludeRepositoryWildcards` and `ExcludeRepositoryWildcards` match the whole
  `owner/name` of a hosted repository or the path of a local repository. An empty include filter allows every repository
  in scope. Exclusions take precedence.
- `Lfs` defaults to `true`. When several configs select the same repository, one backup runs with LFS enabled if any of
  those configs enables it.

The daemon must be able to read each local source. It reports unreadable and shallow repositories as failures. A partial
clone can also fail if the fetch needs objects the source lacks.

## Backup layout and history

Hosted backups live at `<BackupDirectory>/<Provider>/<Owner>/<Name>.git`. Local backups preserve the source path under
`<BackupDirectory>/Local/`. For example, `/opt/Source/Malterlib` becomes `Local/opt/Source/Malterlib.git`. On Windows, drive
letters become path components and UNC paths go under `Local/UNC/`.

Linked worktrees share one backup. The backup uses the main worktree's path when it can determine it, or the bare
repository's path. If only linked worktrees match and the main path is unknown, it uses the first match in path order.

The backup's `origin` records the source URL or path. Deleting a source leaves its backup on disk. A renamed source
gets a backup at its new path. A replacement source at the same URL or path can continue the backup if its object
format matches. If different sources map to the same backup path, as with a case-only rename on a case-insensitive
file system, the poll reports a conflict. To keep the existing backup, exclude the conflicting source. To back up the
conflicting source, exclude the original source and move its backup first.

| Refs | Contents |
| --- | --- |
| `refs/heads/`, `refs/tags/` | Branches and tags from the last applied update. |
| `refs/backup/deleted/<ref>/<snapshot>` | The old value of a deleted branch or tag. |
| `refs/backup/replaced/<ref>/<snapshot>` | The old value of a branch updated without a fast-forward or a tag that moved. |
| `refs/backup/incoming/` | The fetched refs used to update the live refs. |

The backup's `HEAD` points to the source's default branch. For a local source, this is the branch named by its `HEAD`.
If the source has a detached `HEAD` or the named branch is missing, the backup keeps its current branch if available,
then falls back to its first branch.

An archived ref omits the original `refs/` prefix, as in `refs/backup/deleted/heads/feature/20261211T125705Z`. The snapshot
name comes from the UTC time when the poll starts backing up repositories. If the clock has advanced by less than a
second since the previous snapshot in this process, the daemon uses that snapshot plus one second. A branch named
`feature/20261211T125705Z` can clash with the archive for `feature` at that snapshot and fail the ref update.

The archive captures changes between observed ref states. For example, two force pushes between polls preserve the
branch value seen at the earlier poll. If a poll stops after fetching but before applying ref updates, the next poll
uses its own fetch, so it can miss a branch value seen only by the interrupted fetch. Archived refs stay until explicitly
removed.

### LFS

When branches, tags or archived refs change, Git LFS fetches their objects into the backup's `lfs/objects`. Backup
commands ignore global and system Git config so settings such as `lfs.storage`, credential helpers and URL rewrites
cannot redirect the backup. A local LFS fetch reads that config to locate the source's LFS objects, including a shared
`lfs.storage`. The backup still writes to its own cache.

A local source may lack LFS objects for commits it never checked out. The backup copies the available objects and logs
how many are missing. A later fetch retries them when the refs change.

For a hosted Malterlib LFS release store, Git LFS starts GitBackupManager as its transfer agent. The agent can find
objects in upstream release stores. It uses the backup's provider login when a request needs authentication. Release
assets from public repositories can be downloaded without credentials.

Release stores are recognized by `lfs/index` or a bucket tag such as `lfs/3a7`. The transfer needs neither mib nor MTool.
GitBackupManager ships with the `bsdtar` used to unpack compressed objects.

## Commands

Run these commands while the daemon is running. It creates restored checkouts as its own user.

- `--backup-now` queues a poll after any poll in progress and reports the result.
- `--archived-ref-list` lists archived refs. `--repository` matches `owner/name` or a local path, and `--ref` matches the
  original full ref name. Both accept wildcards. `--kind` accepts `all`, `deleted` or `replaced`. `--before` selects
  snapshots strictly before a UTC cutoff such as `20260101` or `20260101T120000Z`.
- `--archived-ref-remove` uses the same filters and requires `--repository`. Use `--pretend` to preview the removal.
  `--prune` runs Git garbage collection with immediate pruning in each selected repository, even if no refs match.
  That allows a failed prune to be retried after the refs have been removed.
- `--restore` accepts one or more repository names, local paths or wildcard patterns. It requires `--destination` and creates
  hosted checkouts under `<Destination>/<Owner>/<Name>` and local checkouts under `<Destination>/<Path>`. For example,
  `/opt/Source/Malterlib` restores under `<Destination>/opt/Source/Malterlib`. Relative destinations start from the
  daemon's directory. Existing checkouts are protected.
  - The restored repository has the backed-up tags and remote-tracking branches, and `origin` points to the original
    source. The restore checks out the default or first available branch. With no branches, `HEAD` remains unborn and
    no files are checked out.
  - On macOS with APFS and on Linux with file systems such as Btrfs and XFS, the restore attempts to clone Git and LFS
    object files. It copies files when cloning is unavailable or fails, and always copies on Windows. The restored
    repository remains usable if the backup moves or is removed. Git LFS also tries to deduplicate checked-out files
    against the restored cache where supported.
  - The restored LFS cache contains available objects for the checked-out branch. Use `--all-lfs-objects` to include
    every object in the backup, including those for other branches and archived refs. If a backup has an LFS cache but
    lacks some objects, the corresponding files remain pointers and the restore reports their count. A backup with no
    LFS cache restores pointers without a count. Turning off `Lfs` leaves previously fetched objects in the backup.
  - `--archived-refs` adds remote-tracking refs under `origin/backup/`, such as
    `origin/backup/replaced/heads/feature/20261211T125705Z`. A fetch from `origin` with pruning can delete them. A branch
    named `backup` or an overlapping branch under `backup/` can prevent a restore with this option.
- `--lfs-release-store` is the transfer agent entry point used by Git LFS. It is available during the LFS stage of a
  hosted backup. `--working-directory` identifies the bare backup repository.

```sh
./GitBackupManager --restore --destination /srv/Restored --all-lfs-objects 'Malterlib/*'
./GitBackupManager --archived-ref-remove --repository 'Malterlib/*' --kind replaced --before 20260101 --pretend
```
