// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Concurrency/ConcurrencyDefines>
#include <Mib/Git/HostingProvider>
#include <Mib/Time/Time>

namespace NMib::NGit::NBackup
{
	struct CUpdateRefsResult
	{
		umint m_nCreated = 0;
		umint m_nUpdated = 0;
		umint m_nReplaced = 0;        // Non-fast-forward branch updates and moved tags archived under refs/backup/replaced
		umint m_nDeleted = 0;         // Refs archived under refs/backup/deleted
		NStr::CStr m_RefsDigest;      // Digest of current branches and tags plus archived refs after the update
		bool m_bReleaseStore = false; // The fetched tags identify a Malterlib LFS release store
	};

	struct CArchivedRef
	{
		NStr::CStr m_ArchiveRef; // refs/backup/<kind>/<ref without refs/>/<snapshot>
		NStr::CStr m_Kind;       // deleted or replaced
		NStr::CStr m_Snapshot;
		NStr::CStr m_Ref;
		NStr::CStr m_ObjectID;
	};

	struct CLocalRepository
	{
		NStr::CStr m_Path;          // Path of the bare repo, main working tree, or a matched linked worktree if the main one is unknown
		NStr::CStr m_GitDirectory;  // Git directory shared by all worktrees
		NStr::CStr m_DefaultBranch; // Branch named by the source HEAD, empty for a detached HEAD
		NStr::CStr m_ObjectFormat;  // sha1 or sha256
		NStr::CStr m_Error;         // Discovery error for this path, empty on success
		bool m_bShallow = false;
	};

	struct CRestoreOptions
	{
		bool m_bAllLfsObjects = false; // Populate the restored cache with all available LFS objects
		bool m_bArchivedRefs = false;  // Restore archived refs under refs/remotes/origin/backup/
	};

	struct CRestoreResult
	{
		bool m_bClonedFiles = true;     // All Git and LFS object files were cloned from the backup
		bool m_bDeduplicatedLfs = true; // Checked-out LFS files share data with the restored cache where objects exist
		umint m_nMissingLfsFiles = 0;   // Working-tree paths left as pointers because their LFS objects are missing
	};

	struct CBackupLfsResult
	{
		bool m_bFetched = false; // An LFS fetch ran and its result was accepted, even if it transferred no objects
		umint m_nMissing = 0;    // Number of distinct missing LFS objects tolerated for a local source
	};

	struct CReleaseStoreAgent
	{
		NStr::CStr m_Executable;
		NStr::CStr m_Arguments; // Passed as lfs.customtransfer.<name>.args for Git LFS to split
	};

	NStr::CStr fg_SnapshotName(NTime::CTime const &_Time);
	CSystemEnvironment fg_GitEnvironment(NStr::CStr const &_CloneUrl, NStr::CStr const &_AccessToken);
	CSystemEnvironment fg_LocalGitEnvironment();
	CSystemEnvironment fg_LocalLfsEnvironment(NStr::CStr const &_GitDirectory);
	auto fg_FindLocalRepositories(NContainer::TCVector<NStr::CStr> _Wildcards, CSystemEnvironment _Environment) -> NConcurrency::TCFuture<NContainer::TCVector<CLocalRepository>>;

	auto fg_InitRepository(NStr::CStr _Path, NStr::CStr _CloneUrl, NStr::CStr _ObjectFormat, CSystemEnvironment _Environment) -> NConcurrency::TCFuture<void>;
	NConcurrency::TCFuture<CUpdateRefsResult> fg_UpdateRefs(NStr::CStr _Path, NStr::CStr _Snapshot, CSystemEnvironment _Environment);
	NConcurrency::TCFuture<void> fg_SetDefaultBranch(NStr::CStr _Path, NStr::CStr _Branch, CSystemEnvironment _Environment);
	auto fg_BackupLfs(NStr::CStr _Path, CUpdateRefsResult _Refs, CSystemEnvironment _Environment, CReleaseStoreAgent _ReleaseStoreAgent, bool _bLocalSource)
		-> NConcurrency::TCFuture<CBackupLfsResult>
	;

	NConcurrency::TCFuture<NContainer::TCVector<CArchivedRef>> fg_GetArchivedRefs(NStr::CStr _Path, CSystemEnvironment _Environment);
	auto fg_RestoreRepository(NStr::CStr _Path, NStr::CStr _Destination, CRestoreOptions _Options, CSystemEnvironment _Environment) -> NConcurrency::TCFuture<CRestoreResult>;

	auto fg_RemoveArchivedRefs(NStr::CStr _Path, NContainer::TCVector<CArchivedRef> _ArchivedRefs, bool _bPrune, CSystemEnvironment _Environment) -> NConcurrency::TCFuture<void>;
}
