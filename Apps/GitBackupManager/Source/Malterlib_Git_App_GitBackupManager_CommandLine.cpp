// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Encoding/JsonShortcuts>
#include <Mib/CommandLine/TableRenderer>

#include "Malterlib_Git_App_GitBackupManager.h"

namespace NMib::NGit::NGitBackupManager
{
	void CGitBackupManagerActor::fp_BuildCommandLine(CDistributedAppCommandLineSpecification &o_CommandLine)
	{
		CDistributedAppActor::fp_BuildCommandLine(o_CommandLine);

		o_CommandLine.f_SetProgramDescription("Malterlib Git Backup Manager", "Backs up hosted and local Git repositories.");

		auto Section = o_CommandLine.f_AddSection("Backups", "Run backups, restore checkouts and manage archived refs");

		Section.f_RegisterCommand
			(
				{
					"Names"_o= _o["--backup-now"]
					, "Description"_o= "Queue a backup poll after any poll in progress.\n"
				}
				, [this](CEJsonSorted &&_Params, NStorage::TCSharedPointer<CCommandLineControl> &&_pCommandLine)
				{
					return fp_CommandLine_BackupNow(fg_Move(_Params), fg_Move(_pCommandLine));
				}
			)
		;

		Section.f_RegisterCommand
			(
				{
					"Names"_o= _o["--restore"]
					, "Description"_o= "Restore repositories under <Destination>/<Owner>/<Name>, or <Destination>/<Path> for local repositories.\n"
					"Restore sets origin to the original source and checks out the default or first available branch.\n"
					"If the backup has no branches, HEAD remains unborn and no files are checked out.\n"
					, "Options"_o=
					{
						"Destination"_o=
						{
							"Names"_o= _o["--destination"]
							, "Type"_o= ""
							, "Description"_o= "Destination directory. Resolve relative paths from the daemon directory.\n"
						}
						, "AllLfsObjects?"_o=
						{
							"Names"_o= _o["--all-lfs-objects"]
							, "Default"_o= false
							, "Description"_o= "Populate the restored LFS cache with every available object in the backup, including objects for other branches.\n"
						}
						, "ArchivedRefs?"_o=
						{
							"Names"_o= _o["--archived-refs"]
							, "Default"_o= false
							, "Description"_o= "Restore archived refs as remote-tracking refs under origin/backup/. A fetch from origin with pruning can delete them.\n"
						}
					}
					, "Parameters"_o=
					{
						"Repositories..."_o=
						{
							"Type"_o= _o[""]
							, "Description"_o= "Select repositories by owner/name or local path. Wildcards such as Malterlib/* are accepted.\n"
						}
					}
				}
				, [this](CEJsonSorted &&_Params, NStorage::TCSharedPointer<CCommandLineControl> &&_pCommandLine)
				{
					return fp_CommandLine_Restore(fg_Move(_Params), fg_Move(_pCommandLine));
				}
			)
		;

		Section.f_RegisterCommand
			(
				{
					"Names"_o= _o["--lfs-release-store"]
					, "Description"_o= "Run the Malterlib LFS release store agent during the LFS stage of a hosted backup.\n"
					, "Options"_o=
					{
						"WorkingDirectory"_o=
						{
							"Names"_o= _o["--working-directory"]
							, "Type"_o= ""
							, "Description"_o= "Path to the bare backup repository.\n"
						}
					}
				}
				, [this](CEJsonSorted &&_Params, NStorage::TCSharedPointer<CCommandLineControl> &&_pCommandLine)
				{
					return fp_CommandLine_LfsReleaseStore(fg_Move(_Params), fg_Move(_pCommandLine));
				}
			)
		;

		CStr RepositoryDescription = "Match owner/name or a local path. Use wildcards such as Malterlib/* or *.\n";

		auto Option_Repository = "Repository?"_o=
			{
				"Names"_o= _o["--repository"]
				, "Default"_o= "*"
				, "Description"_o= RepositoryDescription
			}
		;
		auto Option_RepositoryRequired = "Repository"_o=
			{
				"Names"_o= _o["--repository"]
				, "Type"_o= ""
				, "Description"_o= RepositoryDescription
			}
		;
		auto Option_Ref = "Ref?"_o=
			{
				"Names"_o= _o["--ref"]
				, "Default"_o= "*"
				, "Description"_o= "Match the original full ref name. Wildcards such as refs/heads/feature/* are accepted.\n"
			}
		;
		auto Option_Kind = "Kind?"_o=
			{
				"Names"_o= _o["--kind"]
				, "Default"_o= "all"
				, "Type"_o= COneOf{"all", "deleted", "replaced"}
				, "Description"_o= "Select all archives, deleted branches and tags, or replaced branch tips and moved tags.\n"
			}
		;
		auto Option_Before = "Before?"_o=
			{
				"Names"_o= _o["--before"]
				, "Type"_o= ""
				, "Description"_o= "Select archives strictly before a UTC cutoff such as 20261201 or 20261201T120000Z.\n"
			}
		;

		Section.f_RegisterCommand
			(
				{
					"Names"_o= _o["--archived-ref-list"]
					, "Description"_o= "List archived values of deleted and replaced branches and tags.\n"
					, "Options"_o=
					{
						Option_Repository
						, Option_Ref
						, Option_Kind
						, Option_Before
						, CTableRenderHelper::fs_OutputTypeOption()
					}
				}
				, [this](CEJsonSorted &&_Params, NStorage::TCSharedPointer<CCommandLineControl> &&_pCommandLine)
				{
					return fp_CommandLine_ArchivedRefList(fg_Move(_Params), fg_Move(_pCommandLine));
				}
			)
		;

		Section.f_RegisterCommand
			(
				{
					"Names"_o= _o["--archived-ref-remove"]
					, "Description"_o= "Remove selected archived refs.\n"
					, "Options"_o=
					{
						Option_RepositoryRequired
						, Option_Ref
						, Option_Kind
						, Option_Before
						, "Pretend?"_o=
						{
							"Names"_o= _o["--pretend"]
							, "Default"_o= false
							, "Description"_o= "Preview which archived refs would be removed.\n"
						}
						, "Prune?"_o=
						{
							"Names"_o= _o["--prune"]
							, "Default"_o= false
							, "Description"_o= "Run Git garbage collection with immediate pruning in each selected backup.\n"
						}
					}
				}
				, [this](CEJsonSorted &&_Params, NStorage::TCSharedPointer<CCommandLineControl> &&_pCommandLine)
				{
					return fp_CommandLine_ArchivedRefRemove(fg_Move(_Params), fg_Move(_pCommandLine));
				}
			)
		;
	}
}
