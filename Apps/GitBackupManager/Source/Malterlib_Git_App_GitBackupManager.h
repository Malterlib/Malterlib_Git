// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Core/Core>
#include <Mib/Concurrency/ConcurrencyManager>
#include <Mib/Concurrency/DistributedDaemon>
#include <Mib/Concurrency/ActorSequencerActor>
#include <Mib/Concurrency/Actor/Timer>
#include <Mib/Git/Backup>
#include <Mib/Git/HostingProvider>
#include <Mib/Git/HostingProviderConfig>
#include <Mib/Time/Stopwatch>

namespace NMib::NGit::NGitBackupManager
{
	constexpr NStr::CStr gc_LocalProvider = gc_Str<"Local">;

	struct CGitBackupManagerActor : public CDistributedAppActor
	{
		CGitBackupManagerActor();
		~CGitBackupManagerActor();

	private:
		struct CProviderConfig
		{
			CStr m_Provider;
			CEJsonSorted m_Authentication;
			TCVector<CStr> m_Organizations;
			TCVector<CStr> m_LocalPaths; // Expanded directory patterns for local repositories
			CGitNameFilter m_RepositoryFilter;
			bool m_bLfs = true;
		};

		struct CConfig
		{
			CStr m_BackupDirectory;
			fp64 m_PollInterval = 60.0 * 60.0; // Minimum time between scheduled poll starts, in seconds
			umint m_MaxConcurrentRepositories = 4;
			TCVector<CProviderConfig> m_ProviderConfigs;
		};

		struct CRepositoryBackup
		{
			CStr m_CloneUrl;
			CStr m_LocalGitDirectory;                       // Shared Git directory for a local source
			CStr m_ObjectFormat;                            // Empty uses Git's default
			CStr m_DefaultBranch;
			CStr m_Path;
			CStr m_Snapshot;                                // Snapshot name used in archive refs
			TCActor<CGitHostingProvider> m_HostingProvider; // Unset for a local repository
			bool m_bLfs = true;
		};

		struct CRepositoryResult
		{
			NBackup::CUpdateRefsResult m_Refs;
			NBackup::CBackupLfsResult m_Lfs;
		};

		struct CReleaseStoreTransfer
		{
			TCActor<CGitHostingProvider> m_HostingProvider;
			CSystemEnvironment m_Environment;
		};

		struct CBackupResult
		{
			umint m_nRepositories = 0;
			umint m_nReplaced = 0;
			umint m_nDeleted = 0;
			TCMap<CStr, CStr> m_Errors; // Error messages keyed by repository or config
		};

		struct CRepositoryOnDisk
		{
			CStr m_Provider;
			CStr m_Repository;   // owner/name, or the path of a local repository
			CStr m_RelativePath; // Backup path relative to the provider directory, without .git
			CStr m_Path;
		};

		struct CArchivedRef
		{
			NBackup::CArchivedRef m_Archived;
			CStr m_Provider;
			CStr m_Repository; // owner/name, or the path of a local repository
		};

		void fp_BuildCommandLine(CDistributedAppCommandLineSpecification &o_CommandLine) override;

		TCFuture<void> fp_StartApp(NEncoding::CEJsonSorted const _Params) override;
		TCFuture<void> fp_StopApp() override;
		TCFuture<void> fp_RegisterSensors();

		static CStr fsp_LocalRelativePath(CStr const &_Path);
		static CStr fsp_LocalPath(CStr const &_RelativePath);
		static auto fsp_SelectArchivedRefs(TCVector<NBackup::CArchivedRef> &&_ArchivedRefs, CEJsonSorted const &_Params, CRepositoryOnDisk const &_Repository) -> TCVector<CArchivedRef>;

		CConfig fp_DefaultConfig() const;
		TCWrapped<CConfig> fp_ParseConfig() const;
		void fp_ApplyConfig();

		TCFuture<void> fp_OnTimer();
		TCFuture<CBackupResult> fp_Poll();
		TCFuture<CBackupResult> fp_BackupAll();
		TCFuture<void> fp_ReportStatus(TCAsyncResult<CBackupResult> _Result);
		CStr fp_NextSnapshot();

		TCFuture<CActorSubscription> fp_LockRepository(CStr _Path);
		TCFuture<CRepositoryResult> fp_BackupRepositorySequenced(TCFuture<CActorSubscription> _Sequence, CRepositoryBackup _Backup);
		TCFuture<CRepositoryResult> fp_BackupRepository(CRepositoryBackup _Backup);

		TCFuture<TCVector<CRepositoryOnDisk>> fp_FindRepositoriesOnDisk();
		auto fp_RestoreRepository(CStr _Path, CStr _Destination, NBackup::CRestoreOptions _Options, CSystemEnvironment _Environment) -> TCFuture<NBackup::CRestoreResult>;
		TCFuture<TCVector<CRepositoryOnDisk>> fp_FindSelectedRepositories(CEJsonSorted _Params);

		TCFuture<uint32> fp_CommandLine_BackupNow(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine);
		TCFuture<uint32> fp_CommandLine_ArchivedRefList(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine);
		TCFuture<uint32> fp_CommandLine_ArchivedRefRemove(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine);
		TCFuture<uint32> fp_CommandLine_Restore(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine);
		TCFuture<uint32> fp_CommandLine_LfsReleaseStore(CEJsonSorted const _Params, NStorage::TCSharedPointer<CCommandLineControl> _pCommandLine);

		CSequencer mp_PollSequencer{"GitBackupManager Poll"};
		TCMap<CStr, CSequencer> mp_RepositorySequencers;             // Serializes polls and commands by lowercased backup path
		TCMap<CStr, CReleaseStoreTransfer> mp_ReleaseStoreTransfers; // Active agent contexts keyed by backup path
		CActorSubscription mp_TimerSubscription;
		CActorSubscription mp_ConfigSubscription;
		CConfig mp_Config;                                           // The last valid config
		CStr mp_ConfigError;                                         // Why the current config is invalid, empty when it is valid
		bool mp_bConfigFileLoaded = false;                           // A config file has been loaded, so its removal is reported as an error
		CDistributedAppSensorReporter::CSensorReporter mp_SensorReporter_Status;
		NTime::CStopwatch mp_SinceLastPoll;
		fp64 mp_SensorPollInterval = 0.0;                            // Poll interval used to set the sensor's expected time between reports
		CTime mp_LastSnapshotTime;
		umint mp_nPollsPending = 0;
	};
}
