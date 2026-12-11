// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/File/File>
#include <Mib/Git/Backup>
#include <Mib/Git/Helpers/Launch>
#include <Mib/Test/Exception>

namespace
{
	using namespace NMib;
	using namespace NMib::NConcurrency;
	using namespace NMib::NContainer;
	using namespace NMib::NFile;
	using namespace NMib::NGit;
	using namespace NMib::NStr;
	using namespace NMib::NTest;

	struct CBackup_Tests : CTest
	{
		void f_DoTests();
	};

	/// A remote with a working tree and a backup of it, in a directory of the test's own.
	struct CBackupFixture : CAllowUnsafeThis
	{
		CBackupFixture();

		TCFuture<CStr> f_Remote(TCVector<CStr> _Params);
		TCFuture<CStr> f_Commit(CStr _Message);
		TCFuture<CStr> f_CommitFile(CStr _Name, CStr _Contents);
		TCFuture<CStr> f_BackupRef(CStr _Ref);
		TCFuture<NBackup::CUpdateRefsResult> f_Update(CStr _Snapshot);

		CStr m_Root;
		CStr m_Remote;
		CStr m_Backup;
		CSystemEnvironment m_RemoteEnvironment;
		CSystemEnvironment m_Environment; // Of the backup, which ignores the global config
	};

	CBackupFixture::CBackupFixture()
		: m_Root(CFile::fs_GetProgramDirectory() / "GitTests" / fg_TestGetCurrentPath())
		, m_Remote(m_Root / "Remote")
		, m_Backup(m_Root / "Backup/GitHub/Malterlib/Remote.git")
		, m_Environment(NBackup::fg_GitEnvironment({}, {}))
	{
		if (CFile::fs_FileExists(m_Root))
			CFile::fs_DeleteDirectoryRecursive(m_Root);
		fg_TestAddCleanupPath(m_Root);

		CFile::fs_CreateDirectory(m_Remote);
		CFile::fs_WriteStringToFile
			(
				m_Root / "gitconfig"
				, "[user]\n\tname = Git Backup Test\n\temail = git-backup-test@example.invalid\n"
				"[commit]\n\tgpgsign = false\n[tag]\n\tgpgsign = false\n[core]\n\thooksPath = no-hooks\n"
				, false
			)
		;

		m_RemoteEnvironment["GIT_CONFIG_GLOBAL"] = m_Root / "gitconfig";
		m_RemoteEnvironment["GIT_CONFIG_NOSYSTEM"] = "1";

		// The tests expect SHA-1 where they don't name a format, whatever the default of the environment they run in
		m_RemoteEnvironment["GIT_DEFAULT_HASH"] = "sha1";
		m_Environment["GIT_DEFAULT_HASH"] = "sha1";
	}

	TCFuture<CStr> CBackupFixture::f_Remote(TCVector<CStr> _Params)
	{
		co_return (co_await fg_LaunchGit(fg_Move(_Params), m_Remote, m_RemoteEnvironment)).f_Trim();
	}

	/// Commits on the checked out branch of the remote and returns the commit
	TCFuture<CStr> CBackupFixture::f_Commit(CStr _Message)
	{
		co_await f_Remote({"commit", "--allow-empty", "-q", "-m", _Message});

		co_return co_await f_Remote({"rev-parse", "HEAD"});
	}

	TCFuture<CStr> CBackupFixture::f_CommitFile(CStr _Name, CStr _Contents)
	{
		CFile::fs_WriteStringToFile(m_Remote / _Name, _Contents, false);
		co_await f_Remote({"add", _Name});

		co_return co_await f_Commit(_Name);
	}

	TCFuture<CStr> CBackupFixture::f_BackupRef(CStr _Ref)
	{
		auto Result = co_await fg_LaunchGitWithResult({"rev-parse", "--verify", "--quiet", _Ref}, m_Backup, m_Environment);

		co_return Result.f_GetStdOut().f_Trim();
	}

	TCFuture<NBackup::CUpdateRefsResult> CBackupFixture::f_Update(CStr _Snapshot)
	{
		co_await NBackup::fg_InitRepository(m_Backup, m_Remote, {}, m_Environment);

		co_return co_await NBackup::fg_UpdateRefs(m_Backup, _Snapshot, m_Environment);
	}

	void CBackup_Tests::f_DoTests()
	{
		DMibTestSuite("SnapshotName")
		{
			DMibExpect(NBackup::fg_SnapshotName(NTime::CTimeConvert::fs_CreateTime(2026, 3, 4, 5, 6, 7)), ==, "20260304T050607Z");
		};

		DMibTestSuite("UpdateRefs") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "main"});
			CStr CommitA = co_await Fixture.f_Commit("A");
			co_await Fixture.f_Remote({"tag", "v1"});
			co_await Fixture.f_Remote({"switch", "-q", "-c", "feature"});
			CStr CommitB = co_await Fixture.f_Commit("B");
			co_await Fixture.f_Remote({"switch", "-q", "main"});

			NBackup::CUpdateRefsResult FirstDigest;

			{
				DMibTestPath("First");
				auto Result = co_await Fixture.f_Update("20260101T000000Z");

				DMibExpect(Result.m_nCreated, ==, 3);
				DMibExpect(Result.m_nUpdated + Result.m_nReplaced + Result.m_nDeleted, ==, 0);
				DMibExpectFalse(Result.m_bReleaseStore);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/main"), ==, CommitA);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/feature"), ==, CommitB);
				DMibExpect(co_await Fixture.f_BackupRef("refs/tags/v1"), ==, CommitA);

				FirstDigest = Result;
			}

			{
				// Without a default branch, as for a detached local repository, HEAD names a branch the backup has instead of git's default
				DMibTestPath("NoDefaultBranch");
				co_await fg_LaunchGit({"symbolic-ref", "HEAD", "refs/heads/absent"}, Fixture.m_Backup, Fixture.m_Environment);
				co_await NBackup::fg_SetDefaultBranch(Fixture.m_Backup, {}, Fixture.m_Environment);

				auto Head = co_await fg_LaunchGit({"symbolic-ref", "HEAD"}, Fixture.m_Backup, Fixture.m_Environment);
				DMibExpect(Head.f_Trim(), ==, "refs/heads/feature");

				// A default branch the backup lacks, as one renamed after it was listed, keeps the branch HEAD names
				co_await NBackup::fg_SetDefaultBranch(Fixture.m_Backup, "renamed", Fixture.m_Environment);
				auto KeptHead = co_await fg_LaunchGit({"symbolic-ref", "HEAD"}, Fixture.m_Backup, Fixture.m_Environment);
				DMibExpect(KeptHead.f_Trim(), ==, "refs/heads/feature");
			}

			{
				DMibTestPath("Unchanged");
				auto Result = co_await Fixture.f_Update("20260101T010000Z");

				DMibExpect(Result.m_nCreated + Result.m_nUpdated + Result.m_nReplaced + Result.m_nDeleted, ==, 0);
				DMibExpect(Result.m_RefsDigest, ==, FirstDigest.m_RefsDigest);
			}

			// Rewrite feature in the source so its new tip does not descend from B.
			CStr CommitC = co_await Fixture.f_Commit("C");
			co_await Fixture.f_Remote({"switch", "-q", "-C", "feature", "main"});
			CStr CommitD = co_await Fixture.f_Commit("D");
			co_await Fixture.f_Remote({"tag", "-d", "v1"});
			co_await Fixture.f_Remote({"branch", "new"});
			co_await Fixture.f_Remote({"switch", "-q", "main"});

			{
				DMibTestPath("Changed");
				auto Result = co_await Fixture.f_Update("20260102T000000Z");

				DMibExpect(Result.m_nCreated, ==, 1);
				DMibExpect(Result.m_nUpdated, ==, 1);
				DMibExpect(Result.m_nReplaced, ==, 1);
				DMibExpect(Result.m_nDeleted, ==, 1);
				DMibExpect(Result.m_RefsDigest, !=, FirstDigest.m_RefsDigest);

				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/main"), ==, CommitC);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/feature"), ==, CommitD);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/new"), ==, CommitD);
				DMibExpect(co_await Fixture.f_BackupRef("refs/tags/v1"), ==, "");
				DMibExpect(co_await Fixture.f_BackupRef("refs/backup/replaced/heads/feature/20260102T000000Z"), ==, CommitB);
				DMibExpect(co_await Fixture.f_BackupRef("refs/backup/deleted/tags/v1/20260102T000000Z"), ==, CommitA);
			}

			// A deleted ref becomes the directory of a new one
			co_await Fixture.f_Remote({"branch", "-D", "new"});
			co_await Fixture.f_Remote({"branch", "new/nested"});

			CStr DirectoryOfDeletedDigest;
			{
				DMibTestPath("DirectoryOfDeleted");
				auto Result = co_await Fixture.f_Update("20260103T000000Z");
				DirectoryOfDeletedDigest = Result.m_RefsDigest;

				DMibExpect(Result.m_nCreated, ==, 1);
				DMibExpect(Result.m_nDeleted, ==, 1);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/new/nested"), ==, CommitC);
				DMibExpect(co_await Fixture.f_BackupRef("refs/backup/deleted/heads/new/20260103T000000Z"), ==, CommitD);
			}

			// The fetch of an interrupted update has moved the incoming refs, but not refs/heads
			co_await Fixture.f_Remote({"switch", "-q", "-C", "feature", "main"});
			CStr CommitE = co_await Fixture.f_Commit("E");
			co_await Fixture.f_Remote({"switch", "-q", "main"});
			co_await fg_LaunchGit({"fetch", "-q", "origin", "+refs/heads/*:refs/backup/incoming/heads/*"}, Fixture.m_Backup, Fixture.m_Environment);

			{
				DMibTestPath("AfterInterrupted");
				auto Result = co_await Fixture.f_Update("20260104T000000Z");

				DMibExpect(Result.m_nReplaced, ==, 1);
				DMibExpect(co_await Fixture.f_BackupRef("refs/heads/feature"), ==, CommitE);
				DMibExpect(co_await Fixture.f_BackupRef("refs/backup/replaced/heads/feature/20260104T000000Z"), ==, CommitD);
			}

			{
				DMibTestPath("ArchivedRefs");
				auto ArchivedRefs = co_await NBackup::fg_GetArchivedRefs(Fixture.m_Backup, Fixture.m_Environment);

				TCMap<CStr, CStr> Found;
				for (auto &ArchivedRef : ArchivedRefs)
					Found[CStr("{} {} {}"_f << ArchivedRef.m_Kind << ArchivedRef.m_Snapshot << ArchivedRef.m_Ref)] = ArchivedRef.m_ObjectID;

				TCMap<CStr, CStr> Expected;
				Expected["replaced 20260102T000000Z refs/heads/feature"] = CommitB;
				Expected["deleted 20260102T000000Z refs/tags/v1"] = CommitA;
				Expected["deleted 20260103T000000Z refs/heads/new"] = CommitD;
				Expected["replaced 20260104T000000Z refs/heads/feature"] = CommitD;

				DMibExpect(Found, ==, Expected);

				TCVector<NBackup::CArchivedRef> ToRemove;
				for (auto &ArchivedRef : ArchivedRefs)
				{
					if (ArchivedRef.m_Snapshot < "20260103")
						ToRemove.f_Insert(ArchivedRef);
				}

				auto DigestBefore = (co_await Fixture.f_Update("20260104T000001Z")).m_RefsDigest;
				co_await NBackup::fg_RemoveArchivedRefs(Fixture.m_Backup, fg_Move(ToRemove), true, Fixture.m_Environment);

				// The digest that LFS is fetched for covers the kept refs, so removing them changes it while the branches and tags stay
				DMibExpect((co_await Fixture.f_Update("20260104T000002Z")).m_RefsDigest, !=, DigestBefore);

				auto Remaining = co_await NBackup::fg_GetArchivedRefs(Fixture.m_Backup, Fixture.m_Environment);
				DMibExpect(Remaining.f_GetLen(), ==, 2);

				// B was only kept by the removed archive ref, so the prune deleted it
				auto CatFile = co_await fg_LaunchGitWithResult({"cat-file", "-e", CommitB}, Fixture.m_Backup, Fixture.m_Environment);
				DMibExpect(CatFile.m_ExitCode, !=, 0);
			}

			// feature goes back to D, so the branches and tags are as they were after DirectoryOfDeleted, and E is kept
			co_await Fixture.f_Remote({"branch", "-f", "feature", CommitD});

			{
				DMibTestPath("Rollback");
				auto Result = co_await Fixture.f_Update("20260105T000000Z");

				DMibExpect(co_await Fixture.f_BackupRef("refs/backup/replaced/heads/feature/20260105T000000Z"), ==, CommitE);
				DMibExpect(Result.m_RefsDigest, !=, DirectoryOfDeletedDigest);
			}

			co_return {};
		};

		DMibTestSuite("Credentials") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			auto Environment = NBackup::fg_GitEnvironment("https://github.com/Malterlib/Git.git", "TestAccessToken");

			// Git LFS writes the GIT_ variables to its logs
			bool bInGitVariable = false;
			for (auto &Variable : Environment.f_Entries())
			{
				if (Variable.f_Key().f_StartsWith("GIT_") && Variable.f_Value().f_Find("TestAccessToken") >= 0)
					bInGitVariable = true;
			}
			DMibExpectFalse(bInGitVariable);

			auto Filled = co_await fg_LaunchGitSendStdIn({"credential", "fill"}, "protocol=https\nhost=github.com\n\n", Fixture.m_Root, Environment);
			DMibExpect(Filled.f_Find("password=TestAccessToken"), >=, 0);

			auto OtherHost = co_await fg_LaunchGitSendStdIn({"credential", "fill"}, "protocol=https\nhost=example.com\n\n", Fixture.m_Root, Environment).f_Wrap();
			DMibExpectTrue(!OtherHost);

			co_return {};
		};

		DMibTestSuite("LocalRepositories") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			CStr Sources = Fixture.m_Root / "Sources";
			auto fGit = [&](TCVector<CStr> &&_Params, CStr const &_Directory) -> TCFuture<CStr>
				{
					return fg_LaunchGit(fg_Move(_Params), _Directory, Fixture.m_RemoteEnvironment);
				}
			;

			CFile::fs_CreateDirectory(Sources / "Plain");
			CFile::fs_CreateDirectory(Sources / "Nested/C");
			co_await fGit({"init", "-q", "-b", "main", "A"}, Sources);
			co_await fGit({"commit", "--allow-empty", "-q", "-m", "A"}, Sources / "A");
			CFile::fs_CreateDirectory(Sources / "A/Sub");
			co_await fGit({"worktree", "add", "-q", "-b", "work", "../A2"}, Sources / "A");
			co_await fGit({"init", "-q", "--bare", "-b", "trunk", "B.git"}, Sources);
			co_await fGit({"init", "-q", "-b", "develop", "."}, Sources / "Nested/C");

			// A tag named like the branch must not change which branch is checked out
			co_await fGit({"commit", "--allow-empty", "-q", "-m", "A2"}, Sources / "A");
			co_await fGit({"tag", "main"}, Sources / "A");

			// The git directory of Separate is SeparateGit, which is passed over as a git directory
			co_await fGit({"init", "-q", "-b", "main", "--separate-git-dir", Sources / "SeparateGit", "Separate"}, Sources);
			co_await fGit({"clone", "-q", "--depth", "1", "file://" + Sources / "A", "Shallow"}, Sources);
			co_await fGit({"init", "-q", "-b", "main", "--object-format=sha256", "Sha256"}, Sources);

			// A linked working tree of a bare repository is that repository, whichever of them is found first
			co_await fGit({"clone", "-q", "--bare", Sources / "A", "BareWithWorkTree.git"}, Sources);
			co_await fGit({"--git-dir", Sources / "BareWithWorkTree.git", "worktree", "add", "-q", "-b", "linked", Sources / "AALinked"}, Sources);

			// A git directory elsewhere that is named .git, and a repository that only a * with nothing for it matches
			CFile::fs_CreateDirectory(Fixture.m_Root / "Storage");
			co_await fGit({"init", "-q", "-b", "main", "--separate-git-dir", Fixture.m_Root / "Storage/.git", "Project"}, Sources);
			co_await fGit({"init", "-q", "-b", "main", "Other"}, Fixture.m_Root);

			// Only a linked working tree of a repository with its git directory elsewhere is matched, so it names the repository and its branch
			// is the default branch
			co_await fGit({"init", "-q", "-b", "main", "--separate-git-dir", Fixture.m_Root / "SeparateOnly.git", "SeparateMain"}, Fixture.m_Root);
			co_await fGit({"commit", "--allow-empty", "-q", "-m", "Main"}, Fixture.m_Root / "SeparateMain");
			co_await fGit({"worktree", "add", "-q", "-b", "release", Fixture.m_Root / "Linked/Only"}, Fixture.m_Root / "SeparateMain");

			// *2 matches with the last 2 of the name
			CFile::fs_CreateDirectory(Fixture.m_Root / "Globs");
			co_await fGit({"init", "-q", "-b", "main", "Project2022"}, Fixture.m_Root / "Globs");

#ifndef DPlatformFamily_Windows
			// Root reads the repository whatever its permissions
			bool bCanLockOut = NSys::fg_UserManagement_GetProcessEffectiveUser() != "0";

			co_await fGit({"init", "-q", "-b", "main", "Unreadable"}, Sources);
			CFile::fs_SetAttributes(Sources / "Unreadable/.git", EFileAttrib_UnixAttributesValid);
			auto RestoreAccess = g_OnScopeExit / [&]
				{
					CFile::fs_SetAttributes(Sources / "Unreadable/.git", EFileAttrib_UnixAttributesValid | EFileAttrib_UserRead | EFileAttrib_UserWrite | EFileAttrib_UserExecute);
				}
			;
#endif

			auto Repositories = co_await NBackup::fg_FindLocalRepositories
				(
					{
						Sources / "*"
						, Sources / "A/*"
						, Fixture.m_Root / "Sour?es/*/C"
						, Fixture.m_Root / "Other*"
						, Fixture.m_Root / "Glob?/*2"
						, Fixture.m_Root / "Linked/*"
						, Fixture.m_Root / "Missing"
					}
					, NBackup::fg_LocalGitEnvironment()
				)
			;

			TCMap<CStr, CStr> Found;
			for (auto &Repository : Repositories)
			{
				CStr RelativePath = CFile::fs_MakePathRelative(Repository.m_Path, Sources);
				auto Mapped = Found(RelativePath);
				{
					DMibTestPath(RelativePath);
					DMibExpectTrue(Mapped.f_WasCreated()); // Each repository once
				}

				*Mapped
					= Repository.m_Error.f_IsEmpty()
					? CStr("{} {} {}"_f << Repository.m_DefaultBranch << Repository.m_ObjectFormat << (Repository.m_bShallow ? "shallow" : "complete"))
					: CStr("unreadable")
				;
			}

			TCMap<CStr, CStr> Expected;
			Expected["A"] = "main sha1 complete";
			Expected["B.git"] = "trunk sha1 complete";
			Expected["Nested/C"] = "develop sha1 complete";
			Expected["Separate"] = "main sha1 complete";
			Expected["Shallow"] = "main sha1 shallow";
			Expected["Sha256"] = "main sha256 complete";
			Expected["BareWithWorkTree.git"] = "main sha1 complete";
			Expected["Project"] = "main sha1 complete";
			Expected["../Other"] = "main sha1 complete";
#ifndef DPlatformFamily_Windows
			Expected["Unreadable"] = bCanLockOut ? "unreadable" : "main sha1 complete";
#endif
			Expected["../Globs/Project2022"] = "main sha1 complete";
			Expected["../Linked/Only"] = "release sha1 complete";
			Expected["../Missing"] = "unreadable"; // A path without wildcards is reported when it isn't there

			DMibExpect(Found, ==, Expected);

			co_return {};
		};

		DMibTestSuite("Restore") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "main"});
			co_await Fixture.f_CommitFile("Main.txt", "Main\n");
			co_await Fixture.f_Remote({"switch", "-q", "-c", "feature"});
			CStr CommitFeature = co_await Fixture.f_CommitFile("Feature.txt", "Feature\n");
			co_await Fixture.f_Remote({"switch", "-q", "main"});
			co_await Fixture.f_Remote({"tag", "main"}); // Named like the default branch, which must still be checked out

			co_await Fixture.f_Update("20260101T000000Z");
			co_await NBackup::fg_SetDefaultBranch(Fixture.m_Backup, "main", Fixture.m_Environment);

			CStr Destination = Fixture.m_Root / "Restored/Malterlib/Remote";
			co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, Destination, {}, Fixture.m_Environment);

			auto fRestored = [&](TCVector<CStr> &&_Params) -> TCFuture<CStr>
				{
					return fg_LaunchGit(fg_Move(_Params), Destination, Fixture.m_Environment);
				}
			;

			DMibExpect(CFile::fs_ReadStringFromFile(Destination / "Main.txt"), ==, "Main\n");
			DMibExpectFalse(CFile::fs_FileExists(Destination / "Feature.txt"));
			DMibExpect((co_await fRestored({"symbolic-ref", "HEAD"})).f_Trim(), ==, "refs/heads/main");
			DMibExpect((co_await fRestored({"rev-parse", "refs/remotes/origin/feature"})).f_Trim(), ==, CommitFeature);
			DMibExpect((co_await fRestored({"remote", "get-url", "origin"})).f_Trim(), ==, Fixture.m_Remote);
			DMibExpect((co_await fRestored({"status", "--porcelain"})).f_Trim(), ==, "");
			DMibExpect((co_await fRestored({"for-each-ref", "--format=%(upstream)", "refs/heads/main"})).f_Trim(), ==, "refs/remotes/origin/main");
			DMibExpect((co_await fRestored({"symbolic-ref", "refs/remotes/origin/HEAD"})).f_Trim(), ==, "refs/remotes/origin/main");

			{
				DMibTestPath("ArchivedRefs");

				// Move feature back to main in the source so the next backup archives its previous tip.
				co_await Fixture.f_Remote({"branch", "-f", "feature", "refs/heads/main"});
				co_await Fixture.f_Update("20260102T000000Z");

				CStr ArchivedDestination = Fixture.m_Root / "RestoredArchived/Malterlib/Remote";
				co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, ArchivedDestination, {.m_bArchivedRefs = true}, Fixture.m_Environment);

				auto Kept = co_await fg_LaunchGit({"rev-parse", "refs/remotes/origin/backup/replaced/heads/feature/20260102T000000Z"}, ArchivedDestination, Fixture.m_Environment);
				DMibExpect(Kept.f_Trim(), ==, CommitFeature);

				// A restore without them made now that the backup has one
				CStr PlainDestination = Fixture.m_Root / "RestoredPlain/Malterlib/Remote";
				co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, PlainDestination, {}, Fixture.m_Environment);

				auto WithoutArchived = co_await fg_LaunchGit({"for-each-ref", "refs/remotes/origin/backup/"}, PlainDestination, Fixture.m_Environment);
				DMibExpect(WithoutArchived.f_Trim(), ==, "");
			}

			auto RestoreAgain = co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, Destination, {}, Fixture.m_Environment).f_Wrap();
			DMibAssertTrue(!RestoreAgain);
			DMibExpect(RestoreAgain.f_GetExceptionStr(), ==, CStr("{} already exists"_f << Destination));

			{
				DMibTestPath("MissingDefaultBranch");
				co_await fg_LaunchGit({"symbolic-ref", "HEAD", "refs/heads/missing"}, Fixture.m_Backup, Fixture.m_Environment);

				// The first branch is checked out instead
				CStr MissingDestination = Fixture.m_Root / "RestoredMissing/Remote";
				co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, MissingDestination, {}, Fixture.m_Environment);

				auto Head = co_await fg_LaunchGit({"symbolic-ref", "HEAD"}, MissingDestination, Fixture.m_Environment);
				DMibExpect(Head.f_Trim(), ==, "refs/heads/feature");
			}

			co_return {};
		};

		DMibTestSuite("MovedSource") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "main"});
			co_await Fixture.f_Commit("A");
			co_await Fixture.f_Update("20260101T000000Z");

			// Another source with the path of the backup, as on a file system that ignores case, is refused
			CStr Moved = Fixture.m_Root / "Moved";
			CFile::fs_RenameFile(Fixture.m_Remote, Moved);
			auto Init = co_await NBackup::fg_InitRepository(Fixture.m_Backup, Moved, {}, Fixture.m_Environment).f_Wrap();
			DMibExpectFalse(Init);

			auto Url = co_await fg_LaunchGit({"config", "remote.origin.url"}, Fixture.m_Backup, Fixture.m_Environment);
			DMibExpect(Url.f_Trim(), ==, Fixture.m_Remote);

			// So is a source with another object format at the same place
			auto Sha256 = co_await NBackup::fg_InitRepository(Fixture.m_Backup, Fixture.m_Remote, "sha256", Fixture.m_Environment).f_Wrap();
			DMibExpectFalse(Sha256);
			DMibExpectTrue(co_await NBackup::fg_InitRepository(Fixture.m_Backup, Fixture.m_Remote, "sha1", Fixture.m_Environment).f_Wrap());

			co_return {};
		};

		DMibTestSuite("HiddenRefs") -> TCFuture<void>
		{
			CBackupFixture Fixture;
			Fixture.m_Environment = NBackup::fg_LocalGitEnvironment();
			Fixture.m_Environment["GIT_DEFAULT_HASH"] = "sha1";

			co_await Fixture.f_Remote({"init", "-q", "-b", "main"});
			co_await Fixture.f_Commit("A");
			co_await Fixture.f_Remote({"branch", "hidden"});
			co_await Fixture.f_Remote({"tag", "v1"});
			co_await Fixture.f_Remote({"config", "--add", "uploadpack.hideRefs", "refs/heads/hidden"});
			co_await Fixture.f_Remote({"config", "--add", "transfer.hideRefs", "refs/tags/"});

			auto Result = co_await Fixture.f_Update("20260101T000000Z");
			DMibExpect(Result.m_nCreated, ==, 3);

			auto Refs = co_await fg_LaunchGit({"for-each-ref", "--format=%(refname)", "refs/heads/", "refs/tags/"}, Fixture.m_Backup, Fixture.m_Environment);
			DMibExpect(Refs.f_Trim(), ==, "refs/heads/hidden\nrefs/heads/main\nrefs/tags/v1");

			co_return {};
		};

		DMibTestSuite("ReleaseStoreTags") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "main"});
			co_await Fixture.f_Commit("A");
			co_await Fixture.f_Remote({"tag", "lfs/v1"});
			co_await Fixture.f_Remote({"tag", "lfs/500"}); // After the last of the 1024 buckets, 3ff

			{
				DMibTestPath("OtherTag");
				auto Result = co_await Fixture.f_Update("20260101T000000Z");
				DMibExpectFalse(Result.m_bReleaseStore);
			}

			co_await Fixture.f_Remote({"tag", "lfs/0a3"});

			{
				DMibTestPath("BucketTag");
				auto Result = co_await Fixture.f_Update("20260102T000000Z");
				DMibExpectTrue(Result.m_bReleaseStore);
			}

			co_return {};
		};

		DMibTestSuite("EmptyRepository") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "trunk"});
			co_await Fixture.f_Update("20260101T000000Z");
			co_await NBackup::fg_SetDefaultBranch(Fixture.m_Backup, "trunk", Fixture.m_Environment);

			auto Head = co_await fg_LaunchGit({"symbolic-ref", "HEAD"}, Fixture.m_Backup, Fixture.m_Environment);
			DMibExpect(Head.f_Trim(), ==, "refs/heads/trunk");

			CStr Destination = Fixture.m_Root / "Restored/Malterlib/Remote";
			co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, Destination, {}, Fixture.m_Environment);

			auto RestoredHead = co_await fg_LaunchGit({"symbolic-ref", "HEAD"}, Destination, Fixture.m_Environment);
			DMibExpect(RestoredHead.f_Trim(), ==, "refs/heads/trunk");

			co_return {};
		};

		DMibTestSuite("Sha256") -> TCFuture<void>
		{
			CBackupFixture Fixture;

			co_await Fixture.f_Remote({"init", "-q", "-b", "main", "--object-format=sha256"});
			co_await Fixture.f_CommitFile("Main.txt", "Main\n");

			co_await NBackup::fg_InitRepository(Fixture.m_Backup, Fixture.m_Remote, "sha256", Fixture.m_Environment);
			auto Result = co_await NBackup::fg_UpdateRefs(Fixture.m_Backup, "20260101T000000Z", Fixture.m_Environment);
			DMibExpect(Result.m_nCreated, ==, 1);

			co_await NBackup::fg_SetDefaultBranch(Fixture.m_Backup, "main", Fixture.m_Environment);

			// An empty directory, as the checkout of a parent repository makes for a submodule, is restored into
			CStr Destination = Fixture.m_Root / "Restored/Malterlib/Remote";
			CFile::fs_CreateDirectory(Destination);
			co_await NBackup::fg_RestoreRepository(Fixture.m_Backup, Destination, {}, Fixture.m_Environment);
			DMibExpect(CFile::fs_ReadStringFromFile(Destination / "Main.txt"), ==, "Main\n");

			co_return {};
		};
	}
}

DMibTestRegister(CBackup_Tests, Malterlib::Git);
