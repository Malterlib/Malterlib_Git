// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/File/File>
#include <Mib/Git/Backup>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	auto CGitBackupManagerActor::fp_RestoreRepository(CStr _Path, CStr _Destination, NBackup::CRestoreOptions _Options, CSystemEnvironment _Environment) -> TCFuture<NBackup::CRestoreResult>
	{
		auto Lock = co_await fp_LockRepository(_Path);

		co_return co_await NBackup::fg_RestoreRepository(_Path, _Destination, _Options, _Environment);
	}

	/// Restores selected backups in destination path order so a parent checkout precedes its nested repositories.
	/// Reports per-repository errors and continues with the remaining restores.
	TCFuture<uint32> CGitBackupManagerActor::fp_CommandLine_Restore(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		// An empty destination would make the restore paths relative to the daemon's working directory.
		if (_Params["Destination"].f_String().f_IsEmpty())
			co_return DMibErrorInstance("--destination can't be empty");

		CStr Destination = CFile::fs_GetExpandedPath(_Params["Destination"].f_String(), mp_State.m_RootDirectory);
		auto Wildcards = _Params["Repositories"].f_StringArray();
		NBackup::CRestoreOptions Options{.m_bAllLfsObjects = _Params["AllLfsObjects"].f_Boolean(), .m_bArchivedRefs = _Params["ArchivedRefs"].f_Boolean()};

		TCMap<CStr, CRepositoryOnDisk> ToRestore;
		TCSet<CStr> MatchedWildcards;
		for (auto &Repository : co_await fp_FindRepositoriesOnDisk())
		{
			bool bMatched = false;
			for (auto &Wildcard : Wildcards)
			{
				if (NStr::fg_StrMatchWildcard(Repository.m_Repository.f_GetStr(), Wildcard.f_GetStr()) == EMatchWildcardResult_WholeStringMatchedAndPatternExhausted)
				{
					MatchedWildcards[Wildcard];
					bMatched = true;
				}
			}

			if (!bMatched)
				continue;

			CStr Path = Destination / Repository.m_RelativePath;
			if (auto *pOther = ToRestore.f_FindEqual(Path))
				co_return DMibErrorInstance("{} {} and {} {} both restore to {}"_f << pOther->m_Provider << pOther->m_Repository << Repository.m_Provider << Repository.m_Repository << Path);

			ToRestore[Path] = Repository;
		}

		if (ToRestore.f_IsEmpty())
			co_return DMibErrorInstance("No backup matches {vs}"_f << Wildcards);

		auto Environment = NBackup::fg_GitEnvironment({}, {});

		umint nFailed = 0;
		for (auto &Wildcard : Wildcards)
		{
			if (MatchedWildcards.f_FindEqual(Wildcard))
				continue;

			++nFailed;
			co_await _pCommandLine->f_StdErr("No backup matches {}\n"_f << Wildcard);
		}

		for (auto &RestoreEntry : ToRestore.f_Entries())
		{
			auto &Path = RestoreEntry.f_Key();
			auto &Repository = RestoreEntry.f_Value();

			// A checkout restored before this one, such as its parent, can have checked out a symbolic link along its path,
			// which would put this checkout outside the destination.
			CStr SymbolicLink;
			{
				auto BlockingActorCheckout = fg_BlockingActor();
				SymbolicLink = co_await
					(
						g_Dispatch(BlockingActorCheckout) / [Destination, RelativePath = Repository.m_RelativePath]() -> CStr
						{
							CStr Current = Destination;
							for (auto &Component : RelativePath.f_Split("/"))
							{
								Current = Current / Component;
								if (CFile::fs_FileExists(Current, EFileAttrib_Link))
									return Current;
							}

							return {};
						}
					)
				;
			}

			if (SymbolicLink)
			{
				++nFailed;
				co_await _pCommandLine->f_StdErr("Could not restore {} {}: {} is a symbolic link\n"_f << Repository.m_Provider << Repository.m_Repository << SymbolicLink);

				continue;
			}

			auto Result = co_await fp_RestoreRepository(Repository.m_Path, Path, Options, Environment).f_Wrap();

			if (Result)
			{
				CStr Notes;
				if (!Result->m_bClonedFiles)
					fg_AddStrSep(Notes, "some object files were copied", ", ");
				if (!Result->m_bDeduplicatedLfs)
					fg_AddStrSep(Notes, "some checked-out LFS files could not be deduplicated", ", ");
				if (Result->m_nMissingLfsFiles)
					fg_AddStrSep(Notes, "{} LFS files left as pointers because their objects are missing"_f << Result->m_nMissingLfsFiles, ", ");

				co_await _pCommandLine->f_StdOut("Restored {} {} to {}{}\n"_f << Repository.m_Provider << Repository.m_Repository << Path << (Notes ? CStr(" ({})"_f << Notes) : CStr()));
			}
			else
			{
				++nFailed;
				co_await _pCommandLine->f_StdErr("Could not restore {} {}: {}\n"_f << Repository.m_Provider << Repository.m_Repository << Result.f_GetExceptionStr());
			}
		}

		co_return nFailed ? 1 : 0;
	}
}
