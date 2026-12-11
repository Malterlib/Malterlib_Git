// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Concurrency/LogError>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	namespace
	{
		constexpr fp64 gc_TimerPeriod = 60.0;
	}

	CGitBackupManagerActor::CGitBackupManagerActor()
		// The first poll can start the LFS agent, so publish its command before polling.
		: CDistributedAppActor(CDistributedAppActor_Settings("GitBackupManager").f_AuditCategory("Malterlib/Git/GitBackupManager").f_CommandLineBeforeAppStart(true))
	{
	}

	CGitBackupManagerActor::~CGitBackupManagerActor() = default;

	TCFuture<void> CGitBackupManagerActor::fp_StartApp(NEncoding::CEJsonSorted const _Params)
	{
		auto OnResume = co_await fp_CheckStoppedOrDestroyedOnResume();

		mp_Config = fp_DefaultConfig();
		mp_ConfigSubscription = mp_State.m_ConfigDatabase.f_OnChange
			(
				g_ActorFunctorWeak / [this]() -> TCFuture<void>
				{
					fp_ApplyConfig();

					co_return {};
				}
			)
		;
		fp_ApplyConfig();

		co_await fp_RegisterSensors();
		fp_Poll().f_DiscardResult();

		// Keep the timer cadence fixed so a reloaded PollInterval can take effect without restarting it.
		mp_TimerSubscription = co_await fg_RegisterTimer
			(
				gc_TimerPeriod
				, [this]() -> TCFuture<void>
				{
					co_await fp_OnTimer();

					co_return {};
				}
			)
		;

		co_return {};
	}

	TCFuture<void> CGitBackupManagerActor::fp_StopApp()
	{
		TCFutureVector<void> Destroys;

		if (mp_TimerSubscription)
			fg_Exchange(mp_TimerSubscription, nullptr)->f_Destroy() > Destroys;

		if (mp_ConfigSubscription)
			fg_Exchange(mp_ConfigSubscription, nullptr)->f_Destroy() > Destroys;

		fg_Move(mp_PollSequencer).f_Destroy() > Destroys;

		for (auto &Sequencer : mp_RepositorySequencers)
			fg_Move(Sequencer).f_Destroy() > Destroys;

		co_await fg_AllDoneWrapped(Destroys);

		co_return {};
	}

	TCFuture<void> CGitBackupManagerActor::fp_RegisterSensors()
	{
		CDistributedAppSensorReporter::CSensorInfo SensorInfo;
		SensorInfo.m_Identifier = "org.malterlib.git.backup-manager.status";
		SensorInfo.m_IdentifierScope = "All Repositories";
		SensorInfo.m_Name = "Backup Manager Status";
		fp64 PollInterval = mp_Config.m_PollInterval;
		SensorInfo.m_ExpectedReportInterval = PollInterval * 2.0;
		SensorInfo.m_Type = NConcurrency::CDistributedAppSensorReporter::ESensorDataType_Status;

		mp_SensorReporter_Status = co_await fp_OpenSensorReporter(fg_Move(SensorInfo));
		mp_SensorPollInterval = PollInterval;

		co_return {};
	}

	TCFuture<void> CGitBackupManagerActor::fp_OnTimer()
	{
		if (mp_nPollsPending)
			co_return {};

		if (mp_SinceLastPoll.f_GetTime() < mp_Config.m_PollInterval)
			co_return {};

		fp_Poll().f_DiscardResult(); // fp_Poll reports failures through the status sensor

		co_return {};
	}

	/// Keeps the last valid config when the new one fails validation, so backups continue while polls report the error.
	void CGitBackupManagerActor::fp_ApplyConfig()
	{
		bool bConfigFileExists = mp_State.m_ConfigDatabase.m_Data.f_IsValid();
		if (!bConfigFileExists && mp_bConfigFileLoaded)
		{
			mp_ConfigError = "The backup manager configuration file is missing, the last valid one stays in use";
			DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}", mp_ConfigError);

			return;
		}

		mp_bConfigFileLoaded = bConfigFileExists;

		auto Config = fp_ParseConfig();
		if (!Config)
		{
			mp_ConfigError = "Invalid backup manager configuration, the last valid one stays in use. {}"_f << Config.f_GetExceptionStr();
			DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}", mp_ConfigError);

			return;
		}

		mp_Config = fg_Move(*Config);
		mp_ConfigError.f_Clear();
	}

	/// Runs one poll after any poll that is running, and reports its result through the status sensor.
	auto CGitBackupManagerActor::fp_Poll() -> TCFuture<CBackupResult>
	{
		++mp_nPollsPending;
		auto Pending = g_OnScopeExit / [this]
			{
				--mp_nPollsPending;
			}
		;

		auto Sequence = co_await mp_PollSequencer.f_Sequence();

		// The daemon can stop while this poll waits in the queue.
		if (mp_State.m_bStoppingApp || f_IsDestroyed())
			co_return DMibErrorInstance("The backup manager is stopping");

		mp_SinceLastPoll.f_Start();

		auto Result = co_await fp_BackupAll().f_Wrap();

		// Reloading the config can change how often the sensor should expect reports.
		if (mp_Config.m_PollInterval != mp_SensorPollInterval)
			co_await fp_RegisterSensors();

		co_await fp_ReportStatus(Result);

		if (!Result)
			co_return Result.f_GetException();

		co_return fg_Move(*Result);
	}

	TCFuture<void> CGitBackupManagerActor::fp_ReportStatus(TCAsyncResult<CBackupResult> _Result)
	{
		CDistributedAppSensorReporter::CStatus Status;
		if (!_Result)
		{
			Status.m_Severity = CDistributedAppSensorReporter::EStatusSeverity_Error;
			Status.m_Description = "Git backup poll failed. {}"_f << _Result.f_GetExceptionStr();

			DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}", Status.m_Description);
		}
		else
		{
			auto &Result = *_Result;

			CStr Summary = "{} repositories backed up"_f << Result.m_nRepositories;
			if (Result.m_nReplaced || Result.m_nDeleted)
				Summary += ". Archived {} replaced and {} deleted refs"_f << Result.m_nReplaced << Result.m_nDeleted;

			if (Result.m_Errors.f_IsEmpty())
			{
				Status.m_Severity = CDistributedAppSensorReporter::EStatusSeverity_Ok;
				Status.m_Description = Summary;
				DMibLogWithCategory(Malterlib/Git/GitBackupManager, Info, "{}", Status.m_Description);
			}
			else
			{
				CStr Failed;
				for (auto &Error : Result.m_Errors.f_Entries())
					fg_AddStrSep(Failed, Error.f_Key(), ", ");

				Status.m_Severity = CDistributedAppSensorReporter::EStatusSeverity_Error;
				Status.m_Description = "{}. {} failures ({})"_f << Summary << Result.m_Errors.f_GetLen() << Failed;
				DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}", Status.m_Description);

				for (auto &Error : Result.m_Errors.f_Entries())
					DMibLogWithCategory(Malterlib/Git/GitBackupManager, Error, "{}: {}", Error.f_Key(), Error.f_Value());
			}
		}

		TCVector<CDistributedAppSensorReporter::CSensorReading> SensorReadings;
		SensorReadings.f_Insert().m_Data = Status;

		if (!mp_SensorReporter_Status.m_fReportReadings.f_IsEmpty())
			co_await mp_SensorReporter_Status.m_fReportReadings(fg_Move(SensorReadings));

		co_return {};
	}

	/// Returns a distinct, increasing snapshot name for each poll in this process.
	CStr CGitBackupManagerActor::fp_NextSnapshot()
	{
		// Advance at least one second even if polls run close together or the clock moves back.
		CTime Time = CTime::fs_NowUTC();
		if (mp_LastSnapshotTime.f_IsValid() && Time < mp_LastSnapshotTime + CTimeSpanConvert::fs_CreateSecondSpan(1))
			Time = mp_LastSnapshotTime + CTimeSpanConvert::fs_CreateSecondSpan(1);

		mp_LastSnapshotTime = Time;

		return NBackup::fg_SnapshotName(Time);
	}

	TCFuture<CActorSubscription> CGitBackupManagerActor::fp_LockRepository(CStr _Path)
	{
		// Shutdown destroys the existing sequencers. Refuse work that could create a new one.
		if (mp_State.m_bStoppingApp || f_IsDestroyed())
			co_return DMibErrorInstance("The backup manager is stopping");

		// A case-only rename can still point to the same backup on disk.
		auto &Sequencer = *mp_RepositorySequencers(_Path.f_LowerCase(), CStr("GitBackupManager Repository"));
		auto Lock = co_await Sequencer.f_Sequence();

		// Shutdown can begin while this call waits for the lock.
		if (mp_State.m_bStoppingApp || f_IsDestroyed())
			co_return DMibErrorInstance("The backup manager is stopping");

		co_return fg_Move(Lock);
	}
}

namespace NMib::NGit
{
	TCActor<CDistributedAppActor> fg_ConstructApp_GitBackupManager()
	{
		return fg_Construct<NGitBackupManager::CGitBackupManagerActor>();
	}
}
