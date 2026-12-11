// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/File/File>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	namespace
	{
		/// The hosted repository's owner/name becomes a path below the provider directory, so require two components without traversal.
		bool fg_IsValidRepositoryName(CStr const &_Repository)
		{
			auto Components = _Repository.f_Split("/");
			if (Components.f_GetLen() != 2 || CFile::fs_HasRelativeComponents(_Repository))
				return false;

			for (auto &Component : Components)
			{
				if (Component.f_IsEmpty() || Component.f_FindChar('\\') >= 0)
					return false;
			}

			return true;
		}
	}

	/// Encodes an absolute source path relative to Local/. Windows drive letters and UNC roots become directory components.
	CStr CGitBackupManagerActor::fsp_LocalRelativePath(CStr const &_Path)
	{
#ifdef DPlatformFamily_Windows
		if (_Path.f_StartsWith("//"))
			return "UNC/" + _Path.f_Extract(2);
#endif

		return _Path.f_RemovePrefix("/").f_Replace(":", "");
	}

	/// Decodes the source path from its relative backup path under Local/.
	CStr CGitBackupManagerActor::fsp_LocalPath(CStr const &_RelativePath)
	{
#ifdef DPlatformFamily_Windows
		if (_RelativePath.f_StartsWith("UNC/"))
			return "//" + _RelativePath.f_Extract(4);

		auto iSeparator = _RelativePath.f_FindChar('/');
		if (iSeparator == 1)
			return _RelativePath.f_Left(1) + ":" + _RelativePath.f_Extract(1);
#endif

		return "/" + _RelativePath;
	}

	auto CGitBackupManagerActor::fp_DefaultConfig() const -> CConfig
	{
		CConfig Config;
		Config.m_BackupDirectory = mp_State.m_RootDirectory / "Repositories";

		return Config;
	}

	auto CGitBackupManagerActor::fp_ParseConfig() const -> TCWrapped<CConfig>
	{
		auto const AppConfig = mp_State.m_ConfigDatabase.m_Data;

		CConfig Config = fp_DefaultConfig();

		if (!AppConfig.f_IsValid()) // Missing config files are represented by an invalid value
			co_return fg_Move(Config);

		if (!AppConfig.f_IsObject())
			co_return DMibErrorInstance("The backup manager configuration must be an object");

		if (auto *pValue = AppConfig.f_GetMember("BackupDirectory"))
		{
			if (!pValue->f_IsString() || pValue->f_String().f_IsEmpty())
				co_return DMibErrorInstance("BackupDirectory must be a nonempty path string");

			Config.m_BackupDirectory = CFile::fs_GetExpandedPath(pValue->f_String(), mp_State.m_RootDirectory);
		}

		if (auto *pValue = AppConfig.f_GetMember("PollInterval"))
		{
			if ((!pValue->f_IsInteger() && !pValue->f_IsFloat()) || pValue->f_AsFloat().f_IsInvalid() || pValue->f_AsFloat() < 60.0)
				co_return DMibErrorInstance("PollInterval must be a number of at least 60 seconds");

			Config.m_PollInterval = pValue->f_AsFloat();
		}

		if (auto *pValue = AppConfig.f_GetMember("MaxConcurrentRepositories"))
		{
			if (!pValue->f_IsInteger() || pValue->f_Integer() < 1)
				co_return DMibErrorInstance("MaxConcurrentRepositories must be a positive integer");

			Config.m_MaxConcurrentRepositories = pValue->f_Integer();
		}

		auto *pConfigs = AppConfig.f_GetMember("Configs");
		if (!pConfigs)
			co_return fg_Move(Config);

		if (!pConfigs->f_IsArray())
			co_return DMibErrorInstance("Configs must be an array");

		for (auto &ProviderConfigJsonCompatible : pConfigs->f_Array())
		{
			CStr Where = "Configs[{}]"_f << Config.m_ProviderConfigs.f_GetLen();
			auto ProviderConfigJson = CEJsonSorted::fs_FromCompatible(ProviderConfigJsonCompatible);

			auto *pProvider = ProviderConfigJson.f_IsObject() ? ProviderConfigJson.f_GetMember("Provider") : nullptr;
			if (!pProvider || !pProvider->f_IsString())
				co_return DMibErrorInstance("{} requires a Provider string naming a Git hosting provider or Local"_f << Where);

			auto &ProviderConfig = Config.m_ProviderConfigs.f_Insert();
			ProviderConfig.m_Provider = pProvider->f_String();

			if (ProviderConfig.m_Provider == gc_LocalProvider)
			{
				co_await fg_CheckConfigKeys
					(
						ProviderConfigJson
						, {"Provider", "Paths", "IncludeRepository", "ExcludeRepository", "IncludeRepositoryWildcards", "ExcludeRepositoryWildcards", "Lfs"}
						, Where
					)
				;

				auto *pPaths = ProviderConfigJson.f_GetMember("Paths");
				if (!pPaths || !pPaths->f_IsStringArray() || pPaths->f_Array().f_IsEmpty())
					co_return DMibErrorInstance("{} requires a nonempty Paths array of directory patterns"_f << Where);

				for (auto &Path : pPaths->f_StringArray())
				{
					if (Path.f_IsEmpty())
						co_return DMibErrorInstance("{} has an empty entry in Paths"_f << Where);

					ProviderConfig.m_LocalPaths.f_Insert(CFile::fs_GetExpandedPath(Path, mp_State.m_RootDirectory));
				}
			}
			else
			{
				co_await fg_CheckConfigKeys
					(
						ProviderConfigJson
						,
						{
							"Provider"
							, "Authentication"
							, "Organizations"
							, "IncludeRepository"
							, "ExcludeRepository"
							, "IncludeRepositoryWildcards"
							, "ExcludeRepositoryWildcards"
							, "Lfs"
						}
						, Where
					)
				;

				if (!CGitHostingProvider::fs_EnumHostingProviders().f_FindEqual(ProviderConfig.m_Provider))
					co_return DMibErrorInstance("{} has an unknown Git hosting provider '{}'"_f << Where << ProviderConfig.m_Provider);

				auto *pAuthentication = ProviderConfigJson.f_GetMember("Authentication");
				if (!pAuthentication || !pAuthentication->f_IsObject() || pAuthentication->f_Object().f_IsEmpty())
					co_return DMibErrorInstance("{} requires a nonempty Authentication object"_f << Where);

				ProviderConfig.m_Authentication = *pAuthentication;

				auto *pOrganizations = ProviderConfigJson.f_GetMember("Organizations");
				if (!pOrganizations || !pOrganizations->f_IsStringArray() || pOrganizations->f_Array().f_IsEmpty())
					co_return DMibErrorInstance("{} requires a nonempty Organizations array of strings"_f << Where);

				ProviderConfig.m_Organizations = pOrganizations->f_StringArray();
				if (ProviderConfig.m_Organizations.f_Contains(CStr()) >= 0)
					co_return DMibErrorInstance("{} has an empty entry in Organizations"_f << Where);
			}

			for (auto *pKey : {"IncludeRepository", "ExcludeRepository", "IncludeRepositoryWildcards", "ExcludeRepositoryWildcards"})
			{
				if (auto *pValue = ProviderConfigJson.f_GetMember(pKey); pValue && !pValue->f_IsStringArray())
					co_return DMibErrorInstance("{} requires {} to be an array of strings"_f << Where << pKey);
			}

			ProviderConfig.m_RepositoryFilter = CGitNameFilter(ProviderConfigJson, "IncludeRepository", "ExcludeRepository", "IncludeRepositoryWildcards", "ExcludeRepositoryWildcards");

			if (auto *pValue = ProviderConfigJson.f_GetMember("Lfs"))
			{
				if (!pValue->f_IsBoolean())
					co_return DMibErrorInstance("Lfs in {} must be true or false"_f << Where);

				ProviderConfig.m_bLfs = pValue->f_Boolean();
			}
		}

		co_return fg_Move(Config);
	}

	/// Reloads the config and runs one backup pass with the last valid config. A config that fails to load or validate, provider
	/// failures and repository failures are reported in the result while the backups proceed.
	auto CGitBackupManagerActor::fp_BackupAll() -> TCFuture<CBackupResult>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		CStr ConfigError;
		if (auto Loaded = co_await mp_State.m_ConfigDatabase.f_Load().f_Wrap(); !Loaded)
		{
			ConfigError = "The backup manager configuration failed to load, the last valid one stays in use. {}"_f << Loaded.f_GetExceptionStr();
			DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}", ConfigError);
		}
		else
			ConfigError = mp_ConfigError;

		// A reload while the poll runs can replace mp_Config.
		CConfig Config = mp_Config;

		// Restrict Unix mode bits to the owner for private backups. ACLs still apply.
		// On Windows, new directories inherit permissions and existing directories keep their ACLs.
		{
			auto BlockingActorCheckout = fg_BlockingActor();
			co_await
				(
					g_Dispatch(BlockingActorCheckout) / [BackupDirectory = Config.m_BackupDirectory]
					{
						CFile::fs_CreateDirectory(BackupDirectory);
#ifndef DPlatformFamily_Windows
						CFile::fs_SetAttributes(BackupDirectory, EFileAttrib_UnixAttributesValid | EFileAttrib_UserRead | EFileAttrib_UserWrite | EFileAttrib_UserExecute);
#endif
					}
				)
			;
		}

		CStr Snapshot = fp_NextSnapshot();
		CBackupResult Result;
		if (ConfigError)
			Result.m_Errors["Configuration"] = ConfigError;

		CSequencer Concurrency("GitBackupManager Repositories", Config.m_MaxConcurrentRepositories);
		TCMap<CStr, CRepositoryBackup> PendingBackups; // Overlapping configs share one backup and combine their Lfs settings
		TCMap<CStr, CStr> LocalBackupNames; // Backup name keyed by shared Git directory

		// Name each local backup using matches from all configs so config order cannot change its path.
		TCMap<CStr, NBackup::CLocalRepository> NamedLocalRepositories;
		{
			TCVector<CStr> AllLocalPaths;
			for (auto &ProviderConfig : Config.m_ProviderConfigs)
				AllLocalPaths.f_Insert(ProviderConfig.m_LocalPaths);

			if (!AllLocalPaths.f_IsEmpty())
			{
				auto AllRepositories = co_await NBackup::fg_FindLocalRepositories(fg_Move(AllLocalPaths), NBackup::fg_LocalGitEnvironment()).f_Wrap();
				if (AllRepositories)
				{
					for (auto &Repository : *AllRepositories)
					{
						if (Repository.m_Error.f_IsEmpty())
							NamedLocalRepositories[Repository.m_GitDirectory] = Repository;
					}
				}
			}
		}

		umint iConfig = 0;
		for (auto &ProviderConfig : Config.m_ProviderConfigs)
		{
			// Include the config index because multiple configs can name the same sources.
			CStr ConfigPlace = "Configs[{}]"_f << iConfig++;
			if (ProviderConfig.m_Provider == gc_LocalProvider)
			{
				CStr ConfigName = "{} {} {}"_f << ConfigPlace << gc_LocalProvider << CStr::fs_Join(ProviderConfig.m_LocalPaths, ", ");

				auto Repositories = co_await NBackup::fg_FindLocalRepositories(ProviderConfig.m_LocalPaths, NBackup::fg_LocalGitEnvironment()).f_Wrap();
				if (!Repositories)
				{
					Result.m_Errors[ConfigName] = "Local repository discovery failed. {}"_f << Repositories.f_GetExceptionStr();
					continue;
				}

				for (auto &MatchedRepository : *Repositories)
				{
					// Apply this config's filter before using the path chosen across configs.
					if (!ProviderConfig.m_RepositoryFilter.f_Matches(MatchedRepository.m_Path))
						continue;

					auto *pNamed = MatchedRepository.m_Error.f_IsEmpty() ? NamedLocalRepositories.f_FindEqual(MatchedRepository.m_GitDirectory) : nullptr;
					auto &Repository = pNamed ? *pNamed : MatchedRepository;

					CStr Name = "{} {}"_f << gc_LocalProvider << Repository.m_Path;
					if (!Repository.m_Error.f_IsEmpty())
					{
						Result.m_Errors[Name] = Repository.m_Error;
						continue;
					}

					if (auto *pBackupName = LocalBackupNames.f_FindEqual(Repository.m_GitDirectory))
					{
						PendingBackups[*pBackupName].m_bLfs |= ProviderConfig.m_bLfs;
						continue;
					}

					// A fetch from a shallow source can silently omit branches with incomplete history.
					if (Repository.m_bShallow)
					{
						Result.m_Errors[Name] = "Cannot back up a shallow repository";
						continue;
					}

					CRepositoryBackup Backup;
					Backup.m_Path = Config.m_BackupDirectory / gc_LocalProvider / (fsp_LocalRelativePath(Repository.m_Path) + ".git");
					Backup.m_CloneUrl = Repository.m_Path;
					Backup.m_LocalGitDirectory = Repository.m_GitDirectory;
					Backup.m_ObjectFormat = Repository.m_ObjectFormat;
					Backup.m_DefaultBranch = Repository.m_DefaultBranch;
					Backup.m_Snapshot = Snapshot;
					Backup.m_bLfs = ProviderConfig.m_bLfs;

					LocalBackupNames[Repository.m_GitDirectory] = Name;
					PendingBackups[Name] = fg_Move(Backup);
				}

				continue;
			}

			CStr ConfigName = "{} {} {}"_f << ConfigPlace << ProviderConfig.m_Provider << CStr::fs_Join(ProviderConfig.m_Organizations, ", ");

			auto HostingProvider = co_await fg_CreateLoggedInGitHostingProvider(ProviderConfig.m_Provider, ProviderConfig.m_Authentication, mp_State.m_RootDirectory).f_Wrap();
			if (!HostingProvider)
			{
				Result.m_Errors[ConfigName] = "Provider login failed. {}"_f << HostingProvider.f_GetExceptionStr();
				continue;
			}

			// One organization that fails to list doesn't stop the backups of the others.
			TCVector<CGitHostingProvider::CGetRepository> Repositories;
			for (auto &Organization : ProviderConfig.m_Organizations)
			{
				auto Listed = co_await (*HostingProvider)(&CGitHostingProvider::f_GetRepositories, TCVector<CStr>{Organization}, false).f_Wrap();
				if (!Listed)
				{
					CStr OrganizationName = "{} {} {}"_f << ConfigPlace << ProviderConfig.m_Provider << Organization;
					Result.m_Errors[OrganizationName] = "Could not list hosted repositories. {}"_f << Listed.f_GetExceptionStr();
					continue;
				}

				Repositories.f_Insert(fg_Move(*Listed));
			}

			for (auto &Repository : Repositories)
			{
				if (!Repository.m_Name || !ProviderConfig.m_RepositoryFilter.f_Matches(*Repository.m_Name))
					continue;

				CStr Name = "{} {}"_f << ProviderConfig.m_Provider << *Repository.m_Name;
				if (auto *pPending = PendingBackups.f_FindEqual(Name))
				{
					pPending->m_bLfs |= ProviderConfig.m_bLfs;
					continue;
				}

				if (Repository.m_bDisabled)
				{
					DMibLogWithCategory(Malterlib/Git/GitBackupManager, Info, "Skipping {} because it is disabled on {}", *Repository.m_Name, ProviderConfig.m_Provider);
					continue;
				}

				if (!fg_IsValidRepositoryName(*Repository.m_Name))
				{
					Result.m_Errors[Name] = "Expected a repository name in owner/name form with valid path components";
					continue;
				}

				if (Repository.m_CloneUrl.f_IsEmpty())
				{
					Result.m_Errors[Name] = "{} did not supply a clone URL"_f << ProviderConfig.m_Provider;
					continue;
				}

				CRepositoryBackup Backup;
				Backup.m_Path = Config.m_BackupDirectory / ProviderConfig.m_Provider / (*Repository.m_Name + ".git");
				Backup.m_CloneUrl = Repository.m_CloneUrl;
				if (Repository.m_DefaultBranch)
					Backup.m_DefaultBranch = *Repository.m_DefaultBranch;
				Backup.m_Snapshot = Snapshot;
				Backup.m_ObjectFormat = "sha1"; // Use the hosted repository format regardless of GIT_DEFAULT_HASH
				Backup.m_HostingProvider = *HostingProvider;
				Backup.m_bLfs = ProviderConfig.m_bLfs;

				PendingBackups[Name] = fg_Move(Backup);
			}
		}

		TCMap<CStr, TCFuture<CRepositoryResult>> Backups;
		for (auto &PendingEntry : PendingBackups.f_Entries())
			Backups[PendingEntry.f_Key()] = fp_BackupRepositorySequenced(Concurrency.f_Sequence(), fg_Move(PendingEntry.f_Value()));

		for (auto &BackupEntry : Backups.f_Entries())
		{
			auto &Name = BackupEntry.f_Key();
			auto RepositoryResult = co_await fg_Move(BackupEntry.f_Value()).f_Wrap();
			if (!RepositoryResult)
			{
				Result.m_Errors[Name] = RepositoryResult.f_GetExceptionStr();
				continue;
			}

			auto &Refs = RepositoryResult->m_Refs;

			if (RepositoryResult->m_Lfs.m_nMissing)
			{
				DMibLogWithCategory
					(
						Malterlib/Git/GitBackupManager
						, Warning
						, "{}: LFS backup is incomplete. The local source is missing {} objects referenced by the backed-up refs"
						, Name
						, RepositoryResult->m_Lfs.m_nMissing
					)
				;
			}

			++Result.m_nRepositories;
			Result.m_nReplaced += Refs.m_nReplaced;
			Result.m_nDeleted += Refs.m_nDeleted;

			if (Refs.m_nCreated || Refs.m_nUpdated || Refs.m_nReplaced || Refs.m_nDeleted || RepositoryResult->m_Lfs.m_bFetched)
			{
				DMibLogWithCategory
					(
						Malterlib/Git/GitBackupManager
						, Info
						, "{}: {} refs created, {} fast-forwarded, {} replaced and archived, {} deleted and archived{}"
						, Name
						, Refs.m_nCreated
						, Refs.m_nUpdated
						, Refs.m_nReplaced
						, Refs.m_nDeleted
						, RepositoryResult->m_Lfs.m_bFetched ? ", LFS fetch completed" : ""
					)
				;
			}
		}

		co_await fg_Move(Concurrency).f_Destroy();

		co_return fg_Move(Result);
	}

	auto CGitBackupManagerActor::fp_BackupRepositorySequenced(TCFuture<CActorSubscription> _Sequence, CRepositoryBackup _Backup) -> TCFuture<CRepositoryResult>
	{
		auto Sequence = co_await fg_Move(_Sequence);

		co_return co_await fp_BackupRepository(fg_Move(_Backup));
	}
}
