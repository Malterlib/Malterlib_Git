// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/File/File>
#include <Mib/Git/Backup>
#include <Mib/Git/LfsReleaseStore>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	auto CGitBackupManagerActor::fp_BackupRepository(CRepositoryBackup _Backup) -> TCFuture<CRepositoryResult>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		auto Lock = co_await fp_LockRepository(_Backup.m_Path);

		bool bLocal = !_Backup.m_HostingProvider;

		CSystemEnvironment Environment;
		if (bLocal)
			Environment = NBackup::fg_LocalGitEnvironment();
		else
		{
			auto AccessToken = co_await _Backup.m_HostingProvider(&CGitHostingProvider::f_GetAccessToken);
			Environment = NBackup::fg_GitEnvironment(_Backup.m_CloneUrl, AccessToken.m_Token);
		}

		co_await NBackup::fg_InitRepository(_Backup.m_Path, _Backup.m_CloneUrl, _Backup.m_ObjectFormat, Environment);

		CRepositoryResult Result;
		Result.m_Refs = co_await NBackup::fg_UpdateRefs(_Backup.m_Path, _Backup.m_Snapshot, Environment);

		co_await NBackup::fg_SetDefaultBranch(_Backup.m_Path, _Backup.m_DefaultBranch, Environment);

		// Local LFS uses the user's storage settings. Only a hosted backup has a provider login for the release store agent.
		if (_Backup.m_bLfs && bLocal)
			Result.m_Lfs = co_await NBackup::fg_BackupLfs(_Backup.m_Path, Result.m_Refs, NBackup::fg_LocalLfsEnvironment(_Backup.m_LocalGitDirectory), {}, true);
		else if (_Backup.m_bLfs)
		{
			// Recheck the token after fetching refs so an expired or nearly expired App token is renewed before the LFS fetch.
			auto AccessToken = co_await _Backup.m_HostingProvider(&CGitHostingProvider::f_GetAccessToken);
			Environment = NBackup::fg_GitEnvironment(_Backup.m_CloneUrl, AccessToken.m_Token);

			if (_Backup.m_Path.f_FindChar('"') >= 0)
				co_return DMibErrorInstance("Hosted LFS backups do not support backup paths containing a double quote");

			mp_ReleaseStoreTransfers[_Backup.m_Path] = CReleaseStoreTransfer{.m_HostingProvider = _Backup.m_HostingProvider, .m_Environment = Environment};
			auto RemoveTransfer = g_OnScopeExit / [this, Path = _Backup.m_Path]
				{
					mp_ReleaseStoreTransfers.f_Remove(Path);
				}
			;

			Result.m_Lfs = co_await NBackup::fg_BackupLfs
				(
					_Backup.m_Path
					, Result.m_Refs
					, Environment
					, NBackup::CReleaseStoreAgent
					{
						.m_Executable = CFile::fs_GetProgramPath()
						, .m_Arguments = "--lfs-release-store --working-directory \"{}\""_f << _Backup.m_Path
					}
					, false
				)
			;
		}

		co_return fg_Move(Result);
	}

	/// Runs the agent in the daemon so it can use the active backup's provider login.
	TCFuture<uint32> CGitBackupManagerActor::fp_CommandLine_LfsReleaseStore(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		CStr WorkingDirectory = _Params["WorkingDirectory"].f_String();

		auto *pTransfer = mp_ReleaseStoreTransfers.f_FindEqual(WorkingDirectory);
		if (!pTransfer)
			co_return DMibErrorInstance("No hosted backup is in the LFS stage for {}"_f << WorkingDirectory);

		TCActor<CLfsReleaseStoreService> ReleaseStore = fg_Construct(_pCommandLine, WorkingDirectory, pTransfer->m_HostingProvider, pTransfer->m_Environment);
		auto Destroy = co_await fg_AsyncDestroy(ReleaseStore);

		co_await ReleaseStore(&CLfsReleaseStoreService::f_InitService);
		co_await ReleaseStore(&CLfsReleaseStoreService::f_WaitForExit);

		co_return 0;
	}
}
