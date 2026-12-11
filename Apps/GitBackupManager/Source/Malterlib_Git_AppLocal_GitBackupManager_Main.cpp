// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Core/Application>

#include "Malterlib_Git_App_GitBackupManager.h"

using namespace NMib;
using namespace NMib::NGit::NGitBackupManager;

struct CGitBackupManager : public CApplication
{
private:
	aint f_Main();
};

aint CGitBackupManager::f_Main()
{
	NConcurrency::CDistributedDaemon Daemon
		{
			"MalterlibGitBackupManager"
			, "Malterlib Git Backup Manager"
			, "Backs up hosted and local Git repositories"
			, []
			{
				return fg_ConstructActor<CGitBackupManagerActor>();
			}
		}
	;

	return Daemon.f_Run();
}

DAppImplement(CGitBackupManager);
