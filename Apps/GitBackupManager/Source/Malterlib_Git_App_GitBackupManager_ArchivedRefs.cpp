// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/CommandLine/TableRenderer>
#include <Mib/File/File>
#include <Mib/Git/Backup>
#include <Mib/Time/Time>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	namespace
	{
		bool fg_MatchesWildcard(CStr const &_String, CStr const &_Wildcard)
		{
			return NStr::fg_StrMatchWildcard(_String.f_GetStr(), _Wildcard.f_GetStr()) == EMatchWildcardResult_WholeStringMatchedAndPatternExhausted;
		}
	}

	auto CGitBackupManagerActor::fp_FindRepositoriesOnDisk() -> TCFuture<TCVector<CRepositoryOnDisk>>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		// Commands are published before startup applies the config.
		co_await fp_WaitForAppStartup();

		CStr BackupDirectory = mp_Config.m_BackupDirectory;

		auto BlockingActorCheckout = fg_BlockingActor();

		co_return co_await
			(
				g_Dispatch(BlockingActorCheckout) / [BackupDirectory]
				{
					TCVector<CRepositoryOnDisk> Repositories;
					if (!CFile::fs_FileExists(BackupDirectory, EFileAttrib_Directory))
						return Repositories;

					for (auto &ProviderPath : CFile::fs_FindFiles(BackupDirectory / "*", EFileAttrib_Directory))
					{
						CStr Provider = CFile::fs_GetFile(ProviderPath);
						if (Provider.f_StartsWith("."))
							continue;

						if (Provider == gc_LocalProvider)
						{
							// Search at any depth without following links or descending into a backup repository.
							CFile::fs_FindFilesGeneral
								(
									ProviderPath / "*"
									, [&](CStr const &_Path, EFileAttrib _Attribs, bool _bPreRecurse) -> bool
									{
										if (!_bPreRecurse || !(_Attribs & EFileAttrib_Directory))
											return false;

										if (!_Path.f_EndsWith(".git") || !CFile::fs_FileExists(_Path / "HEAD", EFileAttrib_File))
											return true;

										CStr RelativePath = CFile::fs_MakePathRelative(_Path, ProviderPath).f_RemoveSuffix(".git");
										Repositories.f_Insert
											(
												CRepositoryOnDisk
												{
													.m_Provider = Provider
													, .m_Repository = fsp_LocalPath(RelativePath)
													, .m_RelativePath = RelativePath
													, .m_Path = _Path
												}
											)
										;

										return false;
									}
									, true
								)
							;

							continue;
						}

						for (auto &OwnerPath : CFile::fs_FindFiles(ProviderPath / "*", EFileAttrib_Directory))
						{
							// Check the suffix separately because the file-search wildcard can miss .github.git when given *.git.
							for (auto &RepositoryPath : CFile::fs_FindFiles(OwnerPath / "*", EFileAttrib_Directory))
							{
								if (!RepositoryPath.f_EndsWith(".git"))
									continue;

								CStr Repository = "{}/{}"_f << CFile::fs_GetFile(OwnerPath) << CFile::fs_GetFileNoExt(RepositoryPath);
								Repositories.f_Insert
									(
										CRepositoryOnDisk
										{
											.m_Provider = Provider
											, .m_Repository = Repository
											, .m_RelativePath = Repository
											, .m_Path = RepositoryPath
										}
									)
								;
							}
						}
					}

					return Repositories;
				}
			)
		;
	}

	auto CGitBackupManagerActor::fsp_SelectArchivedRefs(TCVector<NBackup::CArchivedRef> &&_ArchivedRefs, CEJsonSorted const &_Params, CRepositoryOnDisk const &_Repository)
		-> TCVector<CArchivedRef>
	{
		CStr const &RefWildcard = _Params["Ref"].f_String();
		CStr const &Kind = _Params["Kind"].f_String();
		auto *pBefore = _Params.f_GetMember("Before");
		CStr Before = pBefore ? pBefore->f_String() : CStr();

		TCVector<CArchivedRef> Selected;
		for (auto &ArchivedRef : _ArchivedRefs)
		{
			if (Kind != "all" && ArchivedRef.m_Kind != Kind)
				continue;

			if (!Before.f_IsEmpty() && ArchivedRef.m_Snapshot >= Before)
				continue;

			if (!fg_MatchesWildcard(ArchivedRef.m_Ref, RefWildcard))
				continue;

			Selected.f_Insert
				(
					CArchivedRef
					{
						.m_Archived = fg_Move(ArchivedRef)
						, .m_Provider = _Repository.m_Provider
						, .m_Repository = _Repository.m_Repository
					}
				)
			;
		}

		return Selected;
	}

	auto CGitBackupManagerActor::fp_FindSelectedRepositories(CEJsonSorted _Params) -> TCFuture<TCVector<CRepositoryOnDisk>>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		// Snapshot names compare lexically. Require a valid date, full snapshot name or timestamp prefix at a field boundary.
		if (auto *pBefore = _Params.f_GetMember("Before"))
		{
			CStr const &Before = pBefore->f_String();
			umint Length = Before.f_GetLen();
			constexpr ch8 const *c_pSnapshotPattern = "ddddddddTddddddZ";
			bool bValid = Length == 8 || Length == 9 || Length == 11 || Length == 13 || Length == 15 || Length == 16;
			for (umint iCharacter = 0; bValid && iCharacter < Length; ++iCharacter)
			{
				ch8 Character = Before[iCharacter];
				bValid = c_pSnapshotPattern[iCharacter] == 'd' ? NStr::fg_CharIsNumber(Character) : Character == c_pSnapshotPattern[iCharacter];
			}

			// Validate a partial time using zero for omitted fields.
			if (bValid)
			{
				auto fField = [&](umint _Start)
					{
						return _Start + 2 <= Length ? CStr(Before.f_Extract(_Start, 2)) : CStr("00");
					}
				;

				CStr DateTime = "{}-{}-{} {}:{}:{}"_f << Before.f_Left(4) << fField(4) << fField(6) << fField(9) << fField(11) << fField(13);
				bValid = !!NTime::fg_TryParseDateTimeStr(DateTime);
			}

			if (!bValid)
				co_return DMibErrorInstance("--before requires a UTC date or snapshot cutoff such as 20260101 or 20260101T120000Z");
		}

		CStr RepositoryWildcard = _Params["Repository"].f_String();

		TCVector<CRepositoryOnDisk> Selected;
		for (auto &Repository : co_await fp_FindRepositoriesOnDisk())
		{
			if (fg_MatchesWildcard(Repository.m_Repository, RepositoryWildcard))
				Selected.f_Insert(fg_Move(Repository));
		}

		co_return fg_Move(Selected);
	}

	TCFuture<uint32> CGitBackupManagerActor::fp_CommandLine_BackupNow(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		// Commands are published before startup applies the config.
		co_await fp_WaitForAppStartup();

		auto Result = co_await fp_Poll();

		co_await _pCommandLine->f_StdOut("{} repositories backed up. Archived {} replaced and {} deleted refs\n"_f << Result.m_nRepositories << Result.m_nReplaced << Result.m_nDeleted);

		if (Result.m_Errors.f_IsEmpty())
			co_return 0;

		CStr Errors;
		for (auto &Error : Result.m_Errors.f_Entries())
			Errors += "{}: {}\n"_f << Error.f_Key() << Error.f_Value();

		co_await _pCommandLine->f_StdErr(Errors);

		co_return 1;
	}

	TCFuture<uint32> CGitBackupManagerActor::fp_CommandLine_ArchivedRefList(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		auto Environment = NBackup::fg_GitEnvironment({}, {});
		TCVector<CArchivedRef> ArchivedRefs;
		for (auto &Repository : co_await fp_FindSelectedRepositories(_Params))
		{
			// Read archive refs while holding the same lock as the poll.
			auto Lock = co_await fp_LockRepository(Repository.m_Path);
			ArchivedRefs.f_Insert(fsp_SelectArchivedRefs(co_await NBackup::fg_GetArchivedRefs(Repository.m_Path, Environment), _Params, Repository));
		}

		CTableRenderHelper TableRenderer = _pCommandLine->f_TableRenderer();
		TableRenderer.f_AddHeadings("Repository", "Kind", "Snapshot", "Ref", "Object");
		TableRenderer.f_SetOptions(CTableRenderHelper::EOption_Rounded | CTableRenderHelper::EOption_AvoidRowSeparators);

		for (auto &ArchivedRef : ArchivedRefs)
		{
			TableRenderer.f_AddRow
				(
					"{} {}"_f << ArchivedRef.m_Provider << ArchivedRef.m_Repository
					, ArchivedRef.m_Archived.m_Kind
					, ArchivedRef.m_Archived.m_Snapshot
					, ArchivedRef.m_Archived.m_Ref
					, ArchivedRef.m_Archived.m_ObjectID
				)
			;
		}

		TableRenderer.f_Output(_Params);

		co_return 0;
	}

	TCFuture<uint32> CGitBackupManagerActor::fp_CommandLine_ArchivedRefRemove(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		bool bPretend = _Params["Pretend"].f_Boolean();
		bool bPrune = _Params["Prune"].f_Boolean();

		auto Environment = NBackup::fg_GitEnvironment({}, {});

		umint nRemoved = 0;
		uint32 ExitCode = 0;
		for (auto &Repository : co_await fp_FindSelectedRepositories(_Params))
		{
			CStr Output;
			CStr PruneError;
			{
				// Hold the lock from selection through removal so a poll cannot change the archives between them.
				// Release it before writing output so a slow reader cannot block polls.
				auto Lock = co_await fp_LockRepository(Repository.m_Path);

				TCVector<NBackup::CArchivedRef> ToRemove;
				for (auto &ArchivedRef : fsp_SelectArchivedRefs(co_await NBackup::fg_GetArchivedRefs(Repository.m_Path, Environment), _Params, Repository))
				{
					Output += "{} {} {} {}\n"_f << (bPretend ? "Would remove" : "Removed") << ArchivedRef.m_Provider << ArchivedRef.m_Repository << ArchivedRef.m_Archived.m_ArchiveRef;
					ToRemove.f_Insert(fg_Move(ArchivedRef.m_Archived));
				}

				nRemoved += ToRemove.f_GetLen();
				if (!bPretend && !ToRemove.f_IsEmpty())
					co_await NBackup::fg_RemoveArchivedRefs(Repository.m_Path, fg_Move(ToRemove), false, Environment);

				// Allow a failed prune to be retried after the matching refs have been removed.
				if (!bPretend && bPrune)
				{
					auto Prune = co_await NBackup::fg_RemoveArchivedRefs(Repository.m_Path, {}, true, Environment).f_Wrap();
					if (!Prune)
						PruneError = "Pruning {} {} failed. {}\n"_f << Repository.m_Provider << Repository.m_Repository << Prune.f_GetExceptionStr();
				}
			}

			if (!Output.f_IsEmpty())
				co_await _pCommandLine->f_StdOut(Output);

			if (!PruneError.f_IsEmpty())
			{
				co_await _pCommandLine->f_StdErr(PruneError);
				ExitCode = 1;
			}
		}

		co_await _pCommandLine->f_StdOut("{} {} archived refs\n"_f << (bPretend ? "Would remove" : "Removed") << nRemoved);

		co_return ExitCode;
	}
}
