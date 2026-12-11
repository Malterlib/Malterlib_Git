// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_Backup.h"

#include <Mib/Cryptography/Hashes/SHA>
#include <Mib/Cryptography/RandomID>
#include <Mib/Encoding/Base64>
#include <Mib/File/File>
#include <Mib/File/PathGlob>
#include <Mib/Git/Helpers/Launch>
#include <Mib/Git/LfsReleaseStore>
#include <Mib/Web/HTTP/URL>

namespace NMib::NGit::NBackup
{
	namespace
	{
		constexpr CStr gc_IncomingPrefix = gc_Str<"refs/backup/incoming/">;
		constexpr CStr gc_ReleaseStoreTagPrefix = gc_Str<"refs/tags/lfs/">;
		constexpr CStr gc_LfsStateFile = gc_Str<"MalterlibGitBackupLfs">; // Digest recorded after an accepted LFS fetch
		constexpr CStr gc_LfsCopyingFile = gc_Str<"MalterlibGitBackupLfsCopying">; // Marks a local fetch whose objects may still be hard links
		constexpr CStr gc_LfsCopyFile = gc_Str<"MalterlibGitBackupLfsCopy.tmp">; // Temporary copy used to break a hard link
		constexpr CStr gc_AccessTokenVariable = gc_Str<"MalterlibGitBackupAccessToken">;
		constexpr CStr gc_LfsFilesPathspec = gc_Str<":(attr:filter=lfs)">;
		constexpr CStr gc_NotLfsFilesPathspec = gc_Str<":(exclude,attr:filter=lfs)">;

		/// Appends a Git config entry to the overrides already in the environment.
		void fg_AddGitConfig(CSystemEnvironment &o_Environment, CStr const &_Key, CStr const &_Value)
		{
			umint iConfig = 0;
			if (auto *pCount = o_Environment.f_FindEqual("GIT_CONFIG_COUNT"))
				iConfig = pCount->f_ToInt(umint(0));

			o_Environment[CStr("GIT_CONFIG_KEY_{}"_f << iConfig)] = _Key;
			o_Environment[CStr("GIT_CONFIG_VALUE_{}"_f << iConfig)] = _Value;
			o_Environment["GIT_CONFIG_COUNT"] = "{}"_f << (iConfig + 1);
		}

		/// Expands directory patterns with `*` and `?` in any component. Keeps literal paths so Git can report inaccessible paths.
		TCVector<CStr> fg_ExpandDirectoryWildcards(CStr const &_Pattern)
		{
			// Anchor relative patterns to the current directory so a leading wildcard has a directory to list.
			// The resulting paths must also work as remotes from the backup directory.
			CStr Relative = CFile::fs_GetExpandedPath(_Pattern);
			if (Relative.f_FindChars("*?") < 0)
				return {Relative};

			TCVector<CStr> Directories = {NFile::fg_ExtractPathRoot(Relative)};

			for (auto &Component : Relative.f_Split("/"))
			{
				if (Component.f_IsEmpty())
					continue;

				TCVector<CStr> Matches;
				for (auto &Directory : Directories)
				{
					CStr Path = Directory.f_IsEmpty() ? Component : Directory / Component;

					// Match the entire component here. The fs_FindFiles wildcard can stop at the first 2 and miss Project2022 for *2.
					if (Component.f_FindChars("*?") >= 0)
					{
						if (!CFile::fs_FileExists(Directory, EFileAttrib_Directory))
							continue;

#ifdef DPlatformFamily_Windows
						constexpr bool c_bIgnoreCase = true;
#else
						constexpr bool c_bIgnoreCase = false;
#endif
						NFile::CPathGlob Glob(Component, NFile::EPathGlobDialect::mc_Git, c_bIgnoreCase);
						NFile::CPathGlob::CScratch Scratch;
						for (auto &Found : CFile::fs_FindFiles(Directory / "*", EFileAttrib_Directory))
						{
							auto Name = NFile::CPathGlob::fs_ToText(CFile::fs_GetFile(Found), NFile::EPathGlobDialect::mc_Git);
							if (Glob.f_Match(Name, Name, Scratch))
								Matches.f_Insert(Found);
						}
					}
					else if (CFile::fs_FileExists(Path, EFileAttrib_Directory))
						Matches.f_Insert(Path);
				}

				Directories = fg_Move(Matches);
			}

			return Directories;
		}

		/// Returns nonempty stderr lines after dropping Git LFS warnings and their indented or blank continuation lines.
		TCVector<CStr> fg_LfsReportLines(CStr const &_ErrorOut)
		{
			TCVector<CStr> Lines;
			bool bInWarning = false;
			for (auto &Line : _ErrorOut.f_SplitLine<true>())
			{
				CStr Trimmed = Line.f_Trim();
				if (Line.f_StartsWith("warning:"))
				{
					bInWarning = true;
					continue;
				}

				if (bInWarning && (Trimmed.f_IsEmpty() || Line.f_StartsWith(" ") || Line.f_StartsWith("\t")))
					continue;

				bInWarning = false;
				if (!Trimmed.f_IsEmpty())
					Lines.f_Insert(fg_Move(Trimmed));
			}

			return Lines;
		}

		/// Recognizes the index tag and the three-digit lowercase hex bucket tags. Older release stores may have only bucket tags.
		bool fg_IsReleaseStoreTag(CStr const &_Ref)
		{
			if (!_Ref.f_StartsWith(gc_ReleaseStoreTagPrefix))
				return false;

			CStr Name = _Ref.f_RemovePrefix(gc_ReleaseStoreTagPrefix);
			if (Name == "index")
				return true;

			if (Name.f_GetLen() != 3)
				return false;

			for (umint iCharacter = 0; iCharacter < 3; ++iCharacter)
			{
				ch8 Character = Name[iCharacter];
				if (!NStr::fg_CharIsHexNumber(Character) || (Character >= 'A' && Character <= 'F'))
					return false;
			}

			return CStr("0x" + Name).f_ToInt(uint64(CLfsReleaseStoreService::mc_ReleaseBuckets)) < CLfsReleaseStoreService::mc_ReleaseBuckets;
		}

		/// Returns the branch name from a refs/heads/ ref, or an empty string for other refs.
		CStr fg_BranchName(CStr const &_SymbolicRef)
		{
			if (!_SymbolicRef.f_StartsWith("refs/heads/"))
				return {};

			return _SymbolicRef.f_RemovePrefix("refs/heads/");
		}

		CStr fg_DigestRefs(CStr const &_ForEachRefOutput)
		{
			return NCryptography::CHash_SHA256::fs_DigestFromData(_ForEachRefOutput.f_GetStr(), _ForEachRefOutput.f_GetLen()).f_GetString();
		}

		TCMap<CStr, CStr> fg_ParseRefs(CStr const &_ForEachRefOutput)
		{
			TCMap<CStr, CStr> Refs;
			for (auto Line : _ForEachRefOutput.f_SplitLine())
			{
				CStr ObjectID = NStr::fg_GetStrSepNoTrim(Line, " ");
				if (Line.f_IsEmpty())
					continue;

				Refs[Line] = ObjectID;
			}

			return Refs;
		}
	}

	/// Formats a UTC snapshot timestamp such as 20261211T125705Z. The names sort chronologically.
	CStr fg_SnapshotName(CTime const &_Time)
	{
		return NTime::fg_GetISO8601TimeStr(_Time);
	}

	/// Isolates backup commands from global and system Git config. That config could redirect LFS storage, credentials or URLs.
	/// A nonempty access token goes to a credential helper scoped to the clone URL's scheme and host.
	/// The helper reads the token from a separate variable because Git LFS logs GIT_ variables, including config overrides.
	CSystemEnvironment fg_GitEnvironment(CStr const &_CloneUrl, CStr const &_AccessToken)
	{
		CSystemEnvironment Environment;
#ifdef DPlatformFamily_Windows
		Environment["GIT_CONFIG_GLOBAL"] = "NUL";
#else
		Environment["GIT_CONFIG_GLOBAL"] = "/dev/null";
#endif
		Environment["GIT_CONFIG_NOSYSTEM"] = "1";
		// Git can invoke inherited askpass programs even with terminal prompts disabled.
		Environment["GIT_TERMINAL_PROMPT"] = "0";
		Environment["GIT_ASKPASS"] = "";
		Environment["SSH_ASKPASS"] = "";
		Environment["GCM_INTERACTIVE"] = "never";
		Environment["LC_ALL"] = "C";

		// A low-speed limit keeps a stalled Git HTTP fetch from blocking later polls indefinitely.
		fg_AddGitConfig(Environment, "http.lowSpeedLimit", "1");
		fg_AddGitConfig(Environment, "http.lowSpeedTime", "600");

		// Pin the LFS endpoint, which Git LFS would otherwise take from a .lfsconfig that anyone who can push may change.
		if (!_CloneUrl.f_IsEmpty())
			fg_AddGitConfig(Environment, "lfs.url", (_CloneUrl.f_EndsWith(".git") ? _CloneUrl : _CloneUrl + ".git") + "/info/lfs");

		if (_AccessToken.f_IsEmpty())
			return Environment;

		NWeb::NHTTP::CUrl Url(_CloneUrl);

		Environment[gc_AccessTokenVariable] = _AccessToken;
		fg_AddGitConfig
			(
				Environment
				, "credential.{}://{}.helper"_f << Url.f_GetScheme() << Url.f_GetHost()
				, "!f() { test \"$1\" = get && echo username=x-access-token && echo \"password=$" + gc_AccessTokenVariable + "\"; }; f"
			)
		;

		return Environment;
	}

	/// Allows local backup commands to read repositories owned by another user.
	CSystemEnvironment fg_LocalGitEnvironment()
	{
		auto Environment = fg_GitEnvironment({}, {});
		fg_AddGitConfig(Environment, "safe.directory", "*");

		// A local fetch must see hidden branches and tags or the backup will archive them as deleted.
		// Git strips config overrides from the upload-pack environment, so pass them on its command line.
		fg_AddGitConfig
			(
				Environment
				, "remote.origin.uploadpack"
				, "git -c safe.directory=* -c uploadpack.hideRefs=!refs/heads/ -c uploadpack.hideRefs=!refs/tags/ -c transfer.hideRefs=!refs/heads/"
				" -c transfer.hideRefs=!refs/tags/ upload-pack"
			)
		;

		return Environment;
	}

	/// Reads global and system Git config so a local LFS fetch can find the source's shared lfs.storage.
	/// The backup's own lfs.storage takes precedence for writes. Override lfs.url so the source's .lfsconfig cannot send the fetch to a server.
	CSystemEnvironment fg_LocalLfsEnvironment(CStr const &_GitDirectory)
	{
		auto Environment = fg_LocalGitEnvironment();
		Environment.f_Remove("GIT_CONFIG_GLOBAL");
		Environment.f_Remove("GIT_CONFIG_NOSYSTEM");
		// Git LFS parses the URL, so a # or ? in the path must be encoded. Keep / and the : of a drive letter.
		CStr Path = NWeb::NHTTP::CUrl::fs_PercentEncode(_GitDirectory, "?#[]@!$&'()*+,;=%");
		CStr Url = Path.f_StartsWith("/") ? "file://" + Path : "file:///" + Path;
		fg_AddGitConfig(Environment, "lfs.url", Url);

		// Override both global and URL-specific transfer agent settings to force the local file agent.
		fg_AddGitConfig(Environment, "lfs.standalonetransferagent", "lfs-standalone-file");
		fg_AddGitConfig(Environment, "lfs.{}.standalonetransferagent"_f << Url, "lfs-standalone-file");
		fg_AddGitConfig(Environment, "safe.bareRepository", "all"); // The user's config can disallow implicit access to bare repositories.

		return Environment;
	}

	namespace
	{
		struct CLocalMatch
		{
			CStr m_Directory;
			CStr m_ObjectFormat;
			bool m_bBare = false;
			bool m_bShallow = false;
			CStr m_WorkTreeGitDirectory;  // Per-worktree Git directory, shared Git directory for the main worktree
			bool m_bMainWorkTree = false; // Whether m_Directory is the main worktree
		};

		/// Resolves the repository path and default branch from a discovery match. Run Git in the shared Git directory because
		/// the matched worktree may have disappeared. A launch failure affects only this repository.
		TCFuture<CLocalRepository> fg_DescribeLocalRepository(CStr _GitDirectory, CLocalMatch _Match, CSystemEnvironment _Environment)
		{
			// Keep the matched spelling of bare paths, such as /tmp in place of /private/tmp.
			CStr Path;
			CStr HeadGitDirectory = _GitDirectory;
			if (_Match.m_bBare)
				Path = _Match.m_Directory;
			else if ((co_await fg_LaunchGitWithResult({"--git-dir", _GitDirectory, "config", "--bool", "core.bare"}, _GitDirectory, _Environment)).f_GetStdOut().f_Trim() == "true")
				Path = _GitDirectory;
			else if (_Match.m_bMainWorkTree)
				Path = _Match.m_Directory;
			else
			{
				// A separate Git directory, such as a submodule's, can name its main worktree in core.worktree.
				auto WorkTree = co_await fg_LaunchGitWithResult({"--git-dir", _GitDirectory, "config", "core.worktree"}, _GitDirectory, _Environment);
				if (WorkTree.m_ExitCode == 0)
					Path = CFile::fs_GetExpandedPath(WorkTree.f_GetStdOut().f_Trim(), _GitDirectory);
				else if (CFile::fs_GetFile(_GitDirectory) == ".git")
					Path = CFile::fs_GetPath(_GitDirectory);
				else
				{
					// With no known main worktree, use the matched worktree's own HEAD.
					Path = _Match.m_Directory;
					HeadGitDirectory = _Match.m_WorkTreeGitDirectory;
				}
			}

			auto Head = co_await fg_LaunchGitWithResult({"--git-dir", HeadGitDirectory, "symbolic-ref", "--quiet", "HEAD"}, _GitDirectory, _Environment);

			co_return CLocalRepository
				{
					.m_Path = Path
					, .m_GitDirectory = _GitDirectory
					, .m_DefaultBranch = Head.m_ExitCode == 0 ? fg_BranchName(Head.f_GetStdOut().f_Trim()) : CStr()
					, .m_ObjectFormat = _Match.m_ObjectFormat
					, .m_bShallow = _Match.m_bShallow
				}
			;
		}
	}

	/// Discovers repositories at the matched directories, deduplicating linked worktrees by shared Git directory.
	/// Skips ordinary directories, including subdirectories of worktrees, and reports inaccessible repositories per path.
	TCFuture<TCVector<CLocalRepository>> fg_FindLocalRepositories(TCVector<CStr> _Wildcards, CSystemEnvironment _Environment)
	{
		TCVector<CStr> Directories;
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			Directories = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [_Wildcards]
					{
						TCVector<CStr> Directories;
						for (auto &Wildcard : _Wildcards)
							Directories.f_Insert(fg_ExpandDirectoryWildcards(Wildcard));

						return Directories;
					}
				)
			;
		}

		TCMap<CStr, TCVector<CLocalMatch>> MatchesByGitDirectory;
		TCMap<CStr, CStr> Failures; // Git errors to check for evidence of an unreadable repository
		TCMap<CStr, CStr> LaunchFailures;
		for (auto &Directory : Directories)
		{
			auto RevParse = co_await fg_LaunchGitWithResult
				(
					{
						"rev-parse"
						, "--is-bare-repository"
						, "--is-inside-git-dir"
						, "--is-shallow-repository"
						, "--show-object-format"
						, "--git-dir"
						, "--show-prefix"
						, "--path-format=absolute"
						, "--git-dir"
						, "--git-common-dir"
					}
					, Directory
					, _Environment
				)
				.f_Wrap()
			;

			if (!RevParse)
			{
				LaunchFailures[Directory] = RevParse.f_GetExceptionStr();
				continue;
			}

			if (RevParse->m_ExitCode != 0)
			{
				Failures[Directory] = RevParse->f_GetErrorOut().f_Trim();
				continue;
			}

			auto Lines = RevParse->f_GetStdOut().f_SplitLine(); // The worktree root yields an empty --show-prefix line
			if (Lines.f_GetLen() < 8)
				continue;

			bool bBare = Lines[0] == "true";
			if (!bBare && Lines[1] == "true")
				continue;

			// Git can fall back to a parent repository when it cannot read the one at this path.
			if (bBare ? Lines[4] != "." : !Lines[5].f_IsEmpty())
			{
				Failures[Directory] = "Git found only a parent directory's repository";
				continue;
			}

			CStr GitDirectory = Lines[7];
			MatchesByGitDirectory[GitDirectory].f_Insert
				(
					CLocalMatch
					{
						.m_Directory = Directory
						, .m_ObjectFormat = Lines[3]
						, .m_bBare = bBare
						, .m_bShallow = Lines[2] == "true"
						, .m_WorkTreeGitDirectory = Lines[6]
						, .m_bMainWorkTree = Lines[6] == GitDirectory // Compare both paths as reported by Git, which may use /private/tmp for /tmp
					}
				)
			;
		}

		TCVector<CLocalRepository> Repositories;
		for (auto &MatchesEntry : MatchesByGitDirectory.f_Entries())
		{
			auto &GitDirectory = MatchesEntry.f_Key();
			auto &Matches = MatchesEntry.f_Value();

			// Prefer the main worktree. Otherwise choose the first path so wildcard order cannot change the backup name.
			CLocalMatch const *pMatch = &Matches[0];
			for (auto &Match : Matches)
			{
				if (Match.m_bMainWorkTree != pMatch->m_bMainWorkTree ? Match.m_bMainWorkTree : Match.m_Directory < pMatch->m_Directory)
					pMatch = &Match;
			}

			auto Repository = co_await fg_DescribeLocalRepository(GitDirectory, *pMatch, _Environment).f_Wrap();
			if (Repository)
				Repositories.f_Insert(fg_Move(*Repository));
			else
				Repositories.f_Insert(CLocalRepository{.m_Path = pMatch->m_Directory, .m_Error = "Could not run Git in the repository. {}"_f << Repository.f_GetExceptionStr()});
		}

		// Inspect failed discovery paths for repository metadata so unreadable repositories are reported.
		for (auto &Failure : LaunchFailures.f_Entries())
			Repositories.f_Insert(CLocalRepository{.m_Path = Failure.f_Key(), .m_Error = "Could not run Git in the directory. {}"_f << Failure.f_Value()});

		if (!Failures.f_IsEmpty())
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			Repositories.f_Insert
				(
					co_await
					(
						g_Dispatch(BlockingActorCheckout) / [Failures = fg_Move(Failures)]
						{
							TCVector<CLocalRepository> Unreadable;
							for (auto &Failure : Failures.f_Entries())
							{
								auto &Directory = Failure.f_Key();
								if
								(
									CFile::fs_FileExists(Directory / ".git")
									|| (CFile::fs_FileExists(Directory / "HEAD", EFileAttrib_File) && CFile::fs_FileExists(Directory / "objects", EFileAttrib_Directory))
								)
								{
									Unreadable.f_Insert(CLocalRepository{.m_Path = Directory, .m_Error = "Could not read the Git repository. {}"_f << Failure.f_Value()});
								}
							}

							return Unreadable;
						}
					)
				)
			;
		}

		co_return fg_Move(Repositories);
	}

	/// Initializes a bare backup beside `_Path` and publishes it only after writing its config. An empty `_ObjectFormat` uses Git's default.
	/// Reuses a backup only if its origin matches `_CloneUrl` and its object format matches any supplied format. This also protects against
	/// different sources mapping to the same backup path on a case-insensitive file system.
	TCFuture<void> fg_InitRepository(CStr _Path, CStr _CloneUrl, CStr _ObjectFormat, CSystemEnvironment _Environment)
	{
		_Path = CFile::fs_GetExpandedPath(_Path);
		CStr InitPath = "{}.init-{}"_f << _Path << NCryptography::fg_RandomID();

		{
			auto BlockingActorCheckout = fg_BlockingActor();
			bool bExists = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [_Path, InitPath]
					{
						if (CFile::fs_FileExists(_Path / "HEAD", EFileAttrib_File))
							return true;

						CFile::fs_CreateDirectoryForFile(InitPath);

						return false;
					}
				)
			;

			if (bExists)
			{
				CStr Url = (co_await fg_LaunchGit({"config", "remote.origin.url"}, _Path, _Environment)).f_Trim();
				if (Url != _CloneUrl)
				{
					co_return DMibErrorInstance
						(
							"Backup '{}' has origin '{}'. The requested source '{}' maps to the same backup path. The existing backup can only be updated from its configured origin."_f
							<< _Path
							<< Url
							<< _CloneUrl
						)
					;
				}

				if (!_ObjectFormat.f_IsEmpty())
				{
					CStr ObjectFormat = (co_await fg_LaunchGit({"rev-parse", "--show-object-format"}, _Path, _Environment)).f_Trim();
					if (ObjectFormat != _ObjectFormat)
					{
						co_return DMibErrorInstance
							(
								"Backup {} uses object format {}. Source {} uses {}. Move the existing backup before backing up this source."_f
								<< _Path
								<< ObjectFormat
								<< _CloneUrl
								<< _ObjectFormat
							)
						;
					}
				}

				co_return {};
			}
		}

		auto Cleanup = g_BlockingActorSubscription / [InitPath]
			{
				if (CFile::fs_FileExists(InitPath))
					CFile::fs_DeleteDirectoryRecursive(InitPath);
			}
		;

		TCVector<CStr> InitParams = {"init", "--bare", "--quiet", InitPath};
		if (!_ObjectFormat.f_IsEmpty())
			InitParams.f_Insert("--object-format=" + _ObjectFormat);

		co_await fg_LaunchGit(fg_Move(InitParams), CFile::fs_GetPath(InitPath), _Environment);
		co_await fg_LaunchGit({"config", "remote.origin.url", _CloneUrl}, InitPath, _Environment);

		// Keep automatic maintenance in the foreground so it cannot overlap later ref updates.
		// The backup's objects remain reachable while refs are updated.
		co_await fg_LaunchGit({"config", "gc.autoDetach", "false"}, InitPath, _Environment);
		co_await fg_LaunchGit({"config", "maintenance.autoDetach", "false"}, InitPath, _Environment);

		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [InitPath, _Path]
					{
						CFile::fs_RenameFile(InitPath, _Path);
					}
				)
			;
		}

		co_await Cleanup->f_Destroy();

		co_return {};
	}

	/// Mirrors the fetched branches and tags. Archives deletions under refs/backup/deleted/<ref>/<snapshot> and old values from
	/// non-fast-forward branch updates and moved tags under refs/backup/replaced/<ref>/<snapshot>. Both paths omit the leading refs/ from <ref>.
	/// Supply a snapshot name distinct from earlier updates of this backup. A branch named a/<snapshot> can clash with the archived ref
	/// for branch a at that snapshot because Git cannot use the same path for a ref and a directory.
	///
	/// Each archive ref is created in the transaction that changes the original, keeping its objects reachable. If a poll stops after fetch,
	/// the next poll compares its own fetch with the live refs, so a value seen only in the interrupted fetch can be lost.
	TCFuture<CUpdateRefsResult> fg_UpdateRefs(CStr _Path, CStr _Snapshot, CSystemEnvironment _Environment)
	{
		// With --atomic, pruning a ref such as new and creating new/nested share one transaction and conflict.
		// A non-atomic fetch commits the prune before creating the new ref.
		co_await fg_LaunchGit
			(
				{
					"fetch"
					, "--prune"
					, "--no-tags"
					, "--quiet"
					, "origin"
					, "+refs/heads/*:refs/backup/incoming/heads/*"
					, "+refs/tags/*:refs/backup/incoming/tags/*"
				}
				, _Path
				, _Environment
			)
		;

		auto RefsOutput = co_await fg_LaunchGit({"for-each-ref", "--format=%(objectname) %(refname)", "refs/heads/", "refs/tags/", gc_IncomingPrefix}, _Path, _Environment);

		TCMap<CStr, CStr> Current;
		TCMap<CStr, CStr> Incoming;
		for (auto &RefEntry : fg_ParseRefs(RefsOutput).f_Entries())
		{
			auto &Ref = RefEntry.f_Key();
			if (Ref.f_StartsWith(gc_IncomingPrefix))
				Incoming["refs/" + Ref.f_Extract(gc_IncomingPrefix.f_GetLen())] = RefEntry.f_Value();
			else
				Current[Ref] = RefEntry.f_Value();
		}

		CUpdateRefsResult Result;

		auto fArchiveRef = [&](CStr const &_Kind, CStr const &_Ref) -> CStr
			{
				return "refs/backup/{}/{}/{}"_f << _Kind << _Ref.f_RemovePrefix("refs/") << _Snapshot;
			}
		;

		CStr Deletions;
		CStr Updates;

		for (auto &CurrentEntry : Current.f_Entries())
		{
			auto &Ref = CurrentEntry.f_Key();
			auto &OldObject = CurrentEntry.f_Value();

			auto *pNewObject = Incoming.f_FindEqual(Ref);
			if (!pNewObject)
			{
				Deletions += "create {} {}\n"_f << fArchiveRef("deleted", Ref) << OldObject;
				Deletions += "delete {} {}\n"_f << Ref << OldObject;
				++Result.m_nDeleted;
				continue;
			}

			if (*pNewObject == OldObject)
				continue;

			bool bReplaced = true;
			if (Ref.f_StartsWith("refs/heads/"))
			{
				auto AncestorResult = co_await fg_LaunchGitWithResult({"merge-base", "--is-ancestor", OldObject, *pNewObject}, _Path, _Environment);
				if (AncestorResult.m_ExitCode == 0)
					bReplaced = false;
				else if (AncestorResult.m_ExitCode != 1)
					co_return DMibErrorInstance("Could not check whether {} can fast-forward. {}"_f << Ref << AncestorResult.f_GetCombinedOut().f_Trim());
			}

			if (bReplaced)
			{
				Updates += "create {} {}\n"_f << fArchiveRef("replaced", Ref) << OldObject;
				++Result.m_nReplaced;
			}
			else
				++Result.m_nUpdated;

			Updates += "update {} {} {}\n"_f << Ref << *pNewObject << OldObject;
		}

		for (auto &IncomingEntry : Incoming.f_Entries())
		{
			auto &Ref = IncomingEntry.f_Key();
			if (Current.f_FindEqual(Ref))
				continue;

			Updates += "create {} {}\n"_f << Ref << IncomingEntry.f_Value();
			++Result.m_nCreated;
		}

		// Commit deletions before updates so a deleted ref such as refs/heads/a can become a directory for refs/heads/a/b.
		if (!Deletions.f_IsEmpty())
			co_await fg_LaunchGitSendStdIn({"update-ref", "--stdin"}, Deletions, _Path, _Environment);

		if (!Updates.f_IsEmpty())
			co_await fg_LaunchGitSendStdIn({"update-ref", "--stdin"}, Updates, _Path, _Environment);

		// A rollback can repeat an earlier set of live refs. Include the archive so the digest still changes and LFS fetches its objects.
		Result.m_RefsDigest = fg_DigestRefs
			(
				co_await fg_LaunchGit
				(
					{"for-each-ref", "--format=%(objectname) %(refname)", "refs/heads/", "refs/tags/", "refs/backup/deleted/", "refs/backup/replaced/"}
					, _Path
					, _Environment
				)
			)
		;
		for (auto &IncomingEntry : Incoming.f_Entries())
		{
			if (fg_IsReleaseStoreTag(IncomingEntry.f_Key()))
				Result.m_bReleaseStore = true;
		}

		co_return fg_Move(Result);
	}

	/// Sets the backup's HEAD for future clones. If `_Branch` is empty or missing from the backup, keep a valid HEAD or use
	/// the first branch. With no branches, a supplied name can serve as an unborn HEAD.
	TCFuture<void> fg_SetDefaultBranch(CStr _Path, CStr _Branch, CSystemEnvironment _Environment)
	{
		CStr Current = (co_await fg_LaunchGitWithResult({"symbolic-ref", "--quiet", "HEAD"}, _Path, _Environment)).f_GetStdOut().f_Trim();

		CStr Head;
		if (!_Branch.f_IsEmpty() && (co_await fg_LaunchGitWithResult({"rev-parse", "--verify", "--quiet", "refs/heads/" + _Branch}, _Path, _Environment)).m_ExitCode == 0)
			Head = "refs/heads/" + _Branch;
		else if (Current.f_StartsWith("refs/heads/") && (co_await fg_LaunchGitWithResult({"rev-parse", "--verify", "--quiet", Current}, _Path, _Environment)).m_ExitCode == 0)
			co_return {};
		else
		{
			Head = (co_await fg_LaunchGit({"for-each-ref", "--count=1", "--format=%(refname)", "refs/heads/"}, _Path, _Environment)).f_Trim();

			// Preserve the source's initial branch name for an empty repo.
			if (Head.f_IsEmpty() && !_Branch.f_IsEmpty())
				Head = "refs/heads/" + _Branch;
			else if (Head.f_IsEmpty())
				co_return {};
		}

		if (Current == Head)
			co_return {};

		co_await fg_LaunchGit({"symbolic-ref", "HEAD", Head}, _Path, _Environment);

		co_return {};
	}

	/// Fetches LFS objects for all backup refs, including archived refs. Reuses a completed fetch for the same digest.
	/// Uses `_ReleaseStoreAgent` for a detected release store when the caller provides an executable.
	///
	/// A local LFS cache can lack objects for commits the source never checked out. With `_bLocalSource`, missing objects are counted
	/// and retried on a later fetch if the refs change or the fetch was interrupted. New or replaced local objects are detached from
	/// the source's hard links so changes at the source cannot alter the backup.
	TCFuture<CBackupLfsResult> fg_BackupLfs(CStr _Path, CUpdateRefsResult _Refs, CSystemEnvironment _Environment, CReleaseStoreAgent _ReleaseStoreAgent, bool _bLocalSource)
	{
		CBackupLfsResult Result;

		CStr StateFile = _Path / gc_LfsStateFile;

		CStr FetchedForRefs;
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			FetchedForRefs = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [StateFile, CopyingFile = _Path / gc_LfsCopyingFile]() -> CStr
					{
						// Retry an interrupted hard-link cleanup even when the refs still match the recorded digest.
						if (!CFile::fs_FileExists(StateFile, EFileAttrib_File) || CFile::fs_FileExists(CopyingFile, EFileAttrib_File))
							return {};

						return CFile::fs_ReadStringFromFile(StateFile).f_Trim();
					}
				)
			;
		}

		if (FetchedForRefs == _Refs.m_RefsDigest)
			co_return Result;

		// Local LFS fetches read the user's Git config. Override its lfs.storage to keep writes in the backup.
		auto Storage = co_await fg_LaunchGitWithResult({"config", "--local", "lfs.storage"}, _Path, _Environment);
		if (Storage.f_GetStdOut().f_Trim() != "lfs")
			co_await fg_LaunchGit({"config", "--local", "lfs.storage", "lfs"}, _Path, _Environment);

		// Configure the agent for this fetch only. Its executable path can change after the backup is written.
		if (_Refs.m_bReleaseStore && !_ReleaseStoreAgent.m_Executable.f_IsEmpty())
		{
			fg_AddGitConfig(_Environment, "lfs.customtransfer.malterlib-release.path", _ReleaseStoreAgent.m_Executable);
			fg_AddGitConfig(_Environment, "lfs.customtransfer.malterlib-release.args", _ReleaseStoreAgent.m_Arguments);
			fg_AddGitConfig(_Environment, "lfs.customtransfer.malterlib-release.concurrent", "true");
			fg_AddGitConfig(_Environment, "lfs.standalonetransferagent", "malterlib-release");
		}

		CStr ObjectsDirectory = _Path / "lfs/objects";
		auto fObjectFiles = [ObjectsDirectory]() -> TCMap<CStr, CUniqueFileIdentifier>
			{
				TCMap<CStr, CUniqueFileIdentifier> Files;
				if (CFile::fs_FileExists(ObjectsDirectory, EFileAttrib_Directory))
				{
					for (auto &File : CFile::fs_FindFiles(ObjectsDirectory / "*", EFileAttrib_File, true, false))
						Files[File] = CFile::fs_GetUniqueIdentifier(File);
				}

				return Files;
			}
		;

		// An interrupted local fetch may have left hard links anywhere in the cache. Treat every object as new on retry.
		CStr CopyingFile = _Path / gc_LfsCopyingFile;
		TCMap<CStr, CUniqueFileIdentifier> ExistingObjects;
		if (_bLocalSource)
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			ExistingObjects = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [fObjectFiles, CopyingFile]() -> TCMap<CStr, CUniqueFileIdentifier>
					{
						if (CFile::fs_FileExists(CopyingFile, EFileAttrib_File))
							return {};

						auto Files = fObjectFiles();
						CFile::fs_WriteStringToFile(CopyingFile, "", false);

						return Files;
					}
				)
			;
		}

		// Invalidate the digest before fetching so a failure forces a retry even if the refs return to an earlier state.
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [StateFile]
					{
						if (CFile::fs_FileExists(StateFile, EFileAttrib_File))
							CFile::fs_DeleteFile(StateFile);
					}
				)
			;
		}

		auto Fetch = co_await fg_LaunchGitWithResult({"lfs", "fetch", "--all", "origin"}, _Path, _Environment);

		// A failed local fetch can still have added hard links.
		if (_bLocalSource)
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [fObjectFiles, ExistingObjects, Copy = _Path / gc_LfsCopyFile, CopyingFile]
					{
						// A repaired object can have the same path and a new file identifier.
						for (auto &ObjectEntry : fObjectFiles().f_Entries())
						{
							auto &File = ObjectEntry.f_Key();
							if (auto *pExisting = ExistingObjects.f_FindEqual(File); pExisting && *pExisting == ObjectEntry.f_Value())
								continue;

							// Keep the temporary copy outside lfs/objects so a retry cannot mistake it for a cached object.
							if (CFile::fs_FileExists(Copy, EFileAttrib_File))
								CFile::fs_DeleteFile(Copy);

							if (!CFile::fs_TryCloneFileData(File, Copy))
								CFile::fs_CopyFile(File, Copy);

							CFile::fs_AtomicReplaceFile(Copy, File);
						}

						CFile::fs_DeleteFile(CopyingFile);
					}
				)
			;
		}

		if (Fetch.m_ExitCode != 0)
		{
			// On a local fetch, tolerate the per-object missing reports and their summary. Leave other errors, such as failed writes, fatal.
			bool bOtherErrors = !_bLocalSource;
			TCSet<CStr> Missing;
			for (auto &Trimmed : fg_LfsReportLines(Fetch.f_GetErrorOut()))
			{
				CStr ObjectID;
				aint nParsed = 0;
				(CStr::CParse("error transferring \"{}\": [0] remote missing object {}") >> ObjectID >> ObjectID).f_Parse(Trimmed, nParsed);
				if (nParsed == 2)
					Missing[ObjectID];
				else if
				(
					!Trimmed.f_StartsWith("error: failed to fetch some objects from")
					&& !Trimmed.f_StartsWith("Fetching ")
					&& !Trimmed.f_StartsWith("fetch: ")
					&& !Trimmed.f_StartsWith("Downloading LFS objects:")
					&& Trimmed != "Ignoring global include / exclude paths to fulfil --all"
				)
				{
					bOtherErrors = true;
				}
			}

			if (bOtherErrors || Missing.f_IsEmpty())
				co_return DMibErrorInstance("Git LFS fetch failed. {}"_f << Fetch.f_GetCombinedOut().f_Trim());

			Result.m_nMissing = Missing.f_GetLen();
		}

		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [StateFile, Digest = _Refs.m_RefsDigest]
					{
						CFile::fs_WriteStringToFile(StateFile, Digest + "\n", false);
					}
				)
			;
		}

		Result.m_bFetched = true;

		co_return Result;
	}

	/// Builds a checkout beside `_Destination` and moves it into place on success. The destination must be absent or empty, as with a
	/// submodule directory created by restoring its parent. Sets origin to the backup's source and checks out the default or first available branch.
	/// If the backup has no branches, HEAD remains unborn and no files are checked out.
	///
	/// Clones object files where possible and copies them elsewhere so the checkout is independent of the backup. Copies or clones the
	/// checked-out branch's LFS objects by default. With m_bAllLfsObjects, includes the entire backed-up LFS cache. Missing LFS objects
	/// in an otherwise available cache leave counted pointers in the checkout. Git LFS attempts to deduplicate working files against the restored
	/// cache if its file-cloning test succeeds. The restore can succeed with separate copies if deduplication is unavailable or fails.
	///
	/// With m_bArchivedRefs, restores archives under origin/backup/. A fetch with pruning can delete them, and a source branch named
	/// backup or an overlapping path under backup/ can prevent the restore.
	TCFuture<CRestoreResult> fg_RestoreRepository(CStr _Path, CStr _Destination, CRestoreOptions _Options, CSystemEnvironment _Environment)
	{
		_Path = CFile::fs_GetExpandedPath(_Path);
		_Destination = CFile::fs_GetExpandedPath(_Destination);
		CStr RestorePath = "{}.restore-{}"_f << _Destination << NCryptography::fg_RandomID();
		CStr GitDirectory = RestorePath / ".git";

		CRestoreResult Result;

		bool bLfs = false;
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			bLfs = co_await co_await
				(
					g_Dispatch(BlockingActorCheckout) / [_Path, _Destination, RestorePath]() -> TCWrapped<bool>
					{
						bool bEmptyDirectory = CFile::fs_FileExists(_Destination, EFileAttrib_Directory) && CFile::fs_FindFiles(_Destination / "*").f_IsEmpty();
						if (CFile::fs_FileExists(_Destination) && !bEmptyDirectory)
							return DMibErrorInstance("{} already exists"_f << _Destination);

						CFile::fs_CreateDirectoryForFile(RestorePath);

						return CFile::fs_FileExists(_Path / "lfs/objects", EFileAttrib_Directory);
					}
				)
			;
		}

		auto Cleanup = g_BlockingActorSubscription / [RestorePath]
			{
				if (CFile::fs_FileExists(RestorePath))
					CFile::fs_DeleteDirectoryRecursive(RestorePath);
			}
		;

		// File paths are relative to both roots. Keep the blocking actor checked out until the file operations finish.
		auto fCloneFiles = [](CStr const &_Source, CStr const &_Destination, TCVector<CStr> const &_Files) -> bool
			{
				bool bCloned = true;
				for (auto &File : _Files)
				{
					CStr Destination = _Destination / File;
					CFile::fs_CreateDirectoryForFile(Destination);

					if (!CFile::fs_TryCloneFileData(_Source / File, Destination))
					{
						CFile::fs_CopyFile(_Source / File, Destination);
						bCloned = false;
					}
				}

				return bCloned;
			}
		;

		auto fFilesIn = [](CStr const &_Directory) -> TCVector<CStr>
			{
				TCVector<CStr> Files;
				if (!CFile::fs_FileExists(_Directory, EFileAttrib_Directory))
					return Files;

				for (auto &File : CFile::fs_FindFiles(_Directory / "*", EFileAttrib_File, true))
				{
					CStr RelativePath = CFile::fs_MakePathRelative(File, _Directory);
					// An alternates file would make the restored repository depend on another object store.
					if (RelativePath != "info/alternates")
						Files.f_Insert(RelativePath);
				}

				return Files;
			}
		;

		CStr RemoteUrl = (co_await fg_LaunchGit({"config", "remote.origin.url"}, _Path, _Environment)).f_Trim();
		CStr DefaultBranch = fg_BranchName((co_await fg_LaunchGitWithResult({"symbolic-ref", "--quiet", "HEAD"}, _Path, _Environment)).f_GetStdOut().f_Trim());
		CStr ObjectFormat = (co_await fg_LaunchGit({"rev-parse", "--show-object-format"}, _Path, _Environment)).f_Trim();

		co_await fg_LaunchGit({"init", "--quiet", "--object-format=" + ObjectFormat, RestorePath}, CFile::fs_GetPath(RestorePath), _Environment);

		// Seed the object store before fetching refs so Git can reuse the local objects.
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			Result.m_bClonedFiles = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [fCloneFiles, fFilesIn, Source = _Path / "objects", Destination = GitDirectory / "objects"]
					{
						return fCloneFiles(Source, Destination, fFilesIn(Source));
					}
				)
			;
		}

		co_await fg_LaunchGit({"remote", "add", "origin", _Path}, RestorePath, _Environment);
		TCVector<CStr> FetchParams = {"fetch", "--quiet", "--no-tags", "origin", "+refs/heads/*:refs/remotes/origin/*", "+refs/tags/*:refs/tags/*"};
		if (_Options.m_bArchivedRefs)
		{
			FetchParams.f_Insert("+refs/backup/deleted/*:refs/remotes/origin/backup/deleted/*");
			FetchParams.f_Insert("+refs/backup/replaced/*:refs/remotes/origin/backup/replaced/*");
		}

		co_await fg_LaunchGit(fg_Move(FetchParams), RestorePath, _Environment);

		CStr RemoteDefaultBranch = "refs/remotes/origin/" + DefaultBranch;
		bool bHasDefaultBranch
			= !DefaultBranch.f_IsEmpty() && (co_await fg_LaunchGitWithResult({"rev-parse", "--verify", "--quiet", RemoteDefaultBranch}, RestorePath, _Environment)).m_ExitCode == 0
		;

		// A poll can stop between fetching a renamed branch and updating HEAD. Fall back to the first branch if one exists.
		if (!bHasDefaultBranch)
		{
			CStr FirstBranch = (co_await fg_LaunchGit({"for-each-ref", "--count=1", "--format=%(refname)", "refs/heads/"}, _Path, _Environment)).f_Trim();
			if (!FirstBranch.f_IsEmpty())
			{
				DefaultBranch = fg_BranchName(FirstBranch);
				RemoteDefaultBranch = "refs/remotes/origin/" + DefaultBranch;
				bHasDefaultBranch = true;
			}
		}

		if (bLfs)
		{
			// Install local filters because the restore ignores global Git config. Set local lfs.storage to keep future LFS writes here too.
			co_await fg_LaunchGit({"lfs", "install", "--local"}, RestorePath, _Environment);
			co_await fg_LaunchGit({"config", "lfs.storage", "lfs"}, RestorePath, _Environment);

			TCVector<CStr> LfsObjects;
			if (_Options.m_bAllLfsObjects)
			{
				auto BlockingActorCheckout = fg_BlockingActor();
				LfsObjects = co_await
					(
						g_Dispatch(BlockingActorCheckout) / [fFilesIn, Source = _Path / "lfs/objects"]
						{
							return fFilesIn(Source);
						}
					)
				;
			}
			else if (bHasDefaultBranch)
			{
				// Several paths can share one LFS object. Copy it once.
				TCSet<CStr> ObjectIDs;
				for (auto &Line : (co_await fg_LaunchGit({"lfs", "ls-files", "--long", RemoteDefaultBranch}, RestorePath, _Environment)).f_SplitLine())
				{
					CStr ObjectID = Line.f_Left(Line.f_FindChar(' '));
					if (ObjectID.f_GetLen() == 64)
						ObjectIDs[ObjectID];
				}

				for (auto &ObjectID : ObjectIDs)
					LfsObjects.f_Insert("{}/{}/{}"_f << ObjectID.f_Left(2) << ObjectID.f_Extract(2, 2) << ObjectID);

				auto BlockingActorCheckout = fg_BlockingActor();
				LfsObjects = co_await
					(
						g_Dispatch(BlockingActorCheckout) / [LfsObjects = fg_Move(LfsObjects), Source = _Path / "lfs/objects"]() mutable
						{
							TCVector<CStr> Existing;
							for (auto &Object : LfsObjects)
							{
								if (CFile::fs_FileExists(Source / Object, EFileAttrib_File))
									Existing.f_Insert(fg_Move(Object));
							}

							return Existing;
						}
					)
				;
			}

			auto BlockingActorCheckout = fg_BlockingActor();
			bool bClonedLfs = co_await
				(
					g_Dispatch(BlockingActorCheckout) / [fCloneFiles, LfsObjects = fg_Move(LfsObjects), Source = _Path / "lfs/objects", Destination = GitDirectory / "lfs/objects"]
					{
						return fCloneFiles(Source, Destination, LfsObjects);
					}
				)
			;

			if (!bClonedLfs)
				Result.m_bClonedFiles = false;
		}

		if (bHasDefaultBranch)
		{
			// The optional origin/HEAD alias can clash with HEAD/<name> or with head on a case-insensitive file system.
			if ((co_await fg_LaunchGitWithResult({"rev-parse", "--verify", "--quiet", "refs/remotes/origin/HEAD"}, RestorePath, _Environment)).m_ExitCode != 0)
				co_await fg_LaunchGitWithResult({"symbolic-ref", "refs/remotes/origin/HEAD", RemoteDefaultBranch}, RestorePath, _Environment);

			// Skip smudging because a missing LFS object would abort Git checkout. Restore the available LFS files separately.
			auto CheckoutEnvironment = _Environment;
			CheckoutEnvironment["GIT_LFS_SKIP_SMUDGE"] = "1";
			co_await fg_LaunchGit({"checkout", "--quiet", "-b", DefaultBranch, "--track", RemoteDefaultBranch}, RestorePath, CheckoutEnvironment);
		}
		else if (!DefaultBranch.f_IsEmpty())
			co_await fg_LaunchGit({"symbolic-ref", "HEAD", "refs/heads/" + DefaultBranch}, RestorePath, _Environment);

		bool bHasLfsFiles = false;
		umint nLfsFiles = 0;
		if (bLfs && bHasDefaultBranch)
		{
			// Git LFS can exit successfully after reporting write errors on stderr. Tolerate only skips for missing objects.
			auto Checkout = co_await fg_LaunchGitWithResult({"lfs", "checkout"}, RestorePath, _Environment);
			if (Checkout.m_ExitCode != 0)
				co_return DMibErrorInstance("Git LFS checkout failed. {}"_f << Checkout.f_GetCombinedOut().f_Trim());

			for (auto &Trimmed : fg_LfsReportLines(Checkout.f_GetErrorOut()))
			{
				if (!Trimmed.f_StartsWith("Checking out LFS objects:") && !Trimmed.f_StartsWith("Skipped checkout for "))
					co_return DMibErrorInstance("Git LFS checkout failed. {}"_f << Checkout.f_GetErrorOut().f_Trim());
			}

			// Match the unquoted path spelling from git lfs ls-files.
			TCSet<CStr> LfsFiles;
			for (auto &File : (co_await fg_LaunchGit({"-c", "core.quotePath=false", "ls-files", "--", gc_LfsFilesPathspec}, RestorePath, _Environment)).f_SplitLine<true>())
				LfsFiles[File];

			// Count only paths with filter=lfs because git lfs ls-files can also list unmanaged files containing pointer text.
			// Check the cache directly because ls-files cannot distinguish a pointer from an object of the same size.
			TCVector<CStr> ObjectIDs;
			for (auto &Line : (co_await fg_LaunchGit({"lfs", "ls-files", "--long"}, RestorePath, _Environment)).f_SplitLine<true>())
			{
				auto iSeparator = Line.f_FindChar(' ');
				if (iSeparator < 4 || !LfsFiles.f_FindEqual(Line.f_Extract(iSeparator + 3)))
					continue;

				ObjectIDs.f_Insert(Line.f_Left(iSeparator));
			}

			nLfsFiles = ObjectIDs.f_GetLen();
			bHasLfsFiles = !ObjectIDs.f_IsEmpty();
			if (bHasLfsFiles)
			{
				auto BlockingActorCheckout = fg_BlockingActor();
				Result.m_nMissingLfsFiles = co_await
					(
						g_Dispatch(BlockingActorCheckout) / [GitDirectory, ObjectIDs]
						{
							umint nMissing = 0;
							for (auto &ObjectID : ObjectIDs)
							{
								if (!CFile::fs_FileExists(GitDirectory / "lfs/objects" / ObjectID.f_Left(2) / ObjectID.f_Extract(2, 2) / ObjectID, EFileAttrib_File))
									++nMissing;
							}

							return nMissing;
						}
					)
				;
			}
		}

		Result.m_bDeduplicatedLfs = !bHasLfsFiles || Result.m_nMissingLfsFiles == nLfsFiles; // No deduplication is needed when every LFS object is missing
		if (bHasLfsFiles)
		{
			auto Test = co_await fg_LaunchGitWithResult({"lfs", "dedup", "--test"}, RestorePath, _Environment);
			if (Test.m_ExitCode == 0)
			{
				auto Dedup = co_await fg_LaunchGitWithResult({"lfs", "dedup"}, RestorePath, _Environment);

				// Git LFS reports clone failures as a skipped path followed by a reason. Missing objects are already counted.
				Result.m_bDeduplicatedLfs = Dedup.m_ExitCode == 0;
				for (auto &Trimmed : fg_LfsReportLines(Dedup.f_GetErrorOut()))
				{
					if (!Trimmed.f_StartsWith("Skipped: ") && Trimmed != "Git LFS object file does not exist")
						Result.m_bDeduplicatedLfs = false;
				}
			}

			// Refresh the index after Git LFS writes to avoid reporting the checked-out files as modified.
			co_await fg_LaunchGit({"update-index", "-q", "--refresh"}, RestorePath, _Environment);
		}

		// A restore leaves old pointer format conversions unstaged, like a clone. Git LFS checkout can stage them.
		if (bHasDefaultBranch)
			co_await fg_LaunchGit({"reset", "--quiet"}, RestorePath, _Environment);

		// Git LFS dedup, and Git LFS checkout with older Git versions, can overwrite unmanaged files containing pointer text.
		if (bLfs && bHasDefaultBranch)
		{
			if ((co_await fg_LaunchGitWithResult({"diff", "--quiet", "--", ".", gc_NotLfsFilesPathspec}, RestorePath, _Environment)).m_ExitCode != 0)
				co_await fg_LaunchGit({"checkout", "--", ".", gc_NotLfsFilesPathspec}, RestorePath, _Environment);
		}

		co_await fg_LaunchGit({"remote", "set-url", "origin", RemoteUrl}, RestorePath, _Environment);

		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [RestorePath, _Destination]
					{
						// Remove only an empty directory. Another restore may have published a checkout since the initial check.
						if (CFile::fs_FileExists(_Destination))
							CFile::fs_DeleteDirectory(_Destination);

						CFile::fs_RenameFile(RestorePath, _Destination);
					}
				)
			;
		}

		co_await Cleanup->f_Destroy();

		co_return fg_Move(Result);
	}

	TCFuture<TCVector<CArchivedRef>> fg_GetArchivedRefs(CStr _Path, CSystemEnvironment _Environment)
	{
		auto RefsOutput = co_await fg_LaunchGit({"for-each-ref", "--format=%(objectname) %(refname)", "refs/backup/deleted/", "refs/backup/replaced/"}, _Path, _Environment);

		TCVector<CArchivedRef> ArchivedRefs;
		for (auto &RefEntry : fg_ParseRefs(RefsOutput).f_Entries())
		{
			auto &ArchiveRef = RefEntry.f_Key();

			// refs/backup/<kind>/<ref without refs/>/<snapshot>
			auto Components = ArchiveRef.f_Split("/");
			if (Components.f_GetLen() < 5)
				continue;

			CStr Kind = Components[2];
			CStr Snapshot = Components.f_GetLast();
			CStr Ref = "refs/" + ArchiveRef.f_RemovePrefix(CStr("refs/backup/{}/"_f << Kind)).f_RemoveSuffix("/" + Snapshot);

			ArchivedRefs.f_Insert
				(
					CArchivedRef
					{
						.m_ArchiveRef = ArchiveRef
						, .m_Kind = Kind
						, .m_Snapshot = Snapshot
						, .m_Ref = Ref
						, .m_ObjectID = RefEntry.f_Value()
					}
				)
			;
		}

		co_return fg_Move(ArchivedRefs);
	}

	/// Deletes the selected archive refs in one transaction, requiring their object IDs to still match.
	/// With `_bPrune`, runs Git garbage collection with immediate pruning, even when the selection is empty.
	TCFuture<void> fg_RemoveArchivedRefs(CStr _Path, TCVector<CArchivedRef> _ArchivedRefs, bool _bPrune, CSystemEnvironment _Environment)
	{
		CStr Deletions;
		for (auto &ArchivedRef : _ArchivedRefs)
		{
			if (!ArchivedRef.m_ArchiveRef.f_StartsWith("refs/backup/deleted/") && !ArchivedRef.m_ArchiveRef.f_StartsWith("refs/backup/replaced/"))
				co_return DMibErrorInstance("Ref {} is outside the deleted and replaced backup namespaces"_f << ArchivedRef.m_ArchiveRef);

			Deletions += "delete {} {}\n"_f << ArchivedRef.m_ArchiveRef << ArchivedRef.m_ObjectID;
		}

		if (!Deletions.f_IsEmpty())
			co_await fg_LaunchGitSendStdIn({"update-ref", "--stdin"}, Deletions, _Path, _Environment);

		if (_bPrune)
			co_await fg_LaunchGit({"gc", "--prune=now", "--quiet"}, _Path, _Environment);

		co_return {};
	}
}
