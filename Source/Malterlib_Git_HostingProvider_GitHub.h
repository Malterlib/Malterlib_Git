// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include "Malterlib_Git_HostingProvider.h"

#include <Mib/Concurrency/ActorSequencerActor>
#include <Mib/Web/HttpClient>

namespace NMib::NGit
{
	struct CGitHubRequestLimiter : public NConcurrency::CActor
	{
		CGitHubRequestLimiter(umint _MaxConcurrent = mc_MaxConcurrentRequests, uint32 _MaxPoints = mc_MaxPointsPerWindow, fp64 _WindowSeconds = mc_WindowSeconds);
		~CGitHubRequestLimiter();

		static NConcurrency::TCWrapped<NConcurrency::TCActor<CGitHubRequestLimiter>> fs_GetShared(NConcurrency::CConcurrencyManager &_Manager);

		NConcurrency::TCFuture<NConcurrency::CActorSubscription> f_Acquire(uint32 _Points, NTime::CTime _NotAfter);
		NConcurrency::TCFuture<void> f_Pause(fp64 _Seconds);

		// GitHub allows 100 concurrent requests and 900 points a minute, where a read costs 1 point and a write 5
		static constexpr umint mc_MaxConcurrentRequests = 20;
		static constexpr uint32 mc_MaxPointsPerWindow = 800;
		static constexpr fp64 mc_WindowSeconds = 60.0;
		static constexpr uint32 mc_ReadPoints = 1;
		static constexpr uint32 mc_WritePoints = 5;

	private:
		struct CSpent
		{
			fp64 m_Time = 0.0; // Of fsp_Now
			uint32 m_Points = 0;
		};

		NConcurrency::TCFuture<void> fp_Destroy() override;
		fp64 fp_WaitSeconds(uint32 _Points);
		static fp64 fsp_Now();

		static constexpr fp64 mcp_MinWaitSeconds = 0.01; // fg_Timeout needs at least a millisecond

		NConcurrency::TCSequencer<void> mp_Sequencer;
		NContainer::TCVector<CSpent> mp_Spent; // The requests started in the last window, oldest first
		fp64 mp_PausedUntil = 0.0;             // Of fsp_Now: requests wait until then for a rate limit to reset
		fp64 mp_WindowSeconds;
		uint32 mp_MaxPoints;
		uint32 mp_nSpentPoints = 0;
	};

	struct CGitHostingProvider_GitHub : public CGitHostingProvider
	{
		struct CFieldTranslationPair
		{
#ifndef DCompiler_MSVC_Workaround
			constexpr
#endif
			COrdering_Strong operator <=> (CFieldTranslationPair const &_Right) const noexcept;

#ifndef DCompiler_MSVC_Workaround
			constexpr
#endif
			COrdering_Strong operator <=> (CStr const &_Right) const noexcept;

			TCStrConst<NStr::CStr> m_GitHubField;
			NStr::CStr m_MalterlibField;
		};

		struct CAppLogin
		{
			CStr m_AppID;
			CSecureByteVector m_PrivateKey; // DER. Secret
			CStr m_InstallationID;          // This field holds only the ID supplied by the login or resolved from its Repository or Owner. It is empty until that ID is known.
			CStr m_Repository;
			CStr m_Owner;
			CStr m_InstallationTargetType;  // This field caches GitHub's target_type for m_InstallationID, even for accounts with no login. It can be empty when the ID is known.
			NTime::CTime m_TokenExpires;
		};

		struct CLoginInstallation
		{
			CStr m_Owner; // This field holds the account login GitHub returns, or an empty string if none is available.
			CStr m_TargetType;
		};

		TCFuture<void> f_Login(CEJsonSorted _LoginDetails) override;
		TCFuture<CAccessToken> f_GetAccessToken() override;
		TCFuture<CAccessToken> f_CreateAccessToken(CCreateAccessToken _Request) override;
		TCFuture<TCVector<CInstallationRepository>> f_ListInstallationRepositories() override;
		TCFuture<CGetRepository> f_CreateRepository(CCreateRepository _CreateRepository) override;
		TCFuture<CGetRepository> f_ForkRepository(CStr _Repository, CForkRepository _ForkRepository) override;
		TCFuture<CGetRepository> f_UpdateRepository(CStr _Repository, CRepository _RepositorySettings) override;
		TCFuture<TCVector<CGetRepository>> f_GetRepositories(TCVector<CStr> _Organizations, bool _bPersonal) override;
		TCFuture<CGetRepository> f_GetRepository(CStr _Repository) override;

		TCFuture<bool> f_IsOrganization(CStr _Owner) override;

		TCFuture<CUser> f_GetAuthenticatedUser() override;

		TCFuture<void> f_RenameBranch(CStr _Repository, CStr _OldName, CStr _NewName) override;

		TCFuture<TCMap<CStr, CBranchProtectionRule>> f_GetBranchProtectionRules(CStr _Repository) override;
		TCFuture<void> f_UpdateBranchProtectionRule(CStr _Repository, CStr _RuleID, CBranchProtectionRule _Rule) override;
		TCFuture<CStr> f_CreateBranchProtectionRule(CStr _Repository, CBranchProtectionRule _Rule) override;
		TCFuture<void> f_DeleteBranchProtectionRule(CStr _Repository, CStr _RuleID) override;
		TCFuture<TCMap<CStr, CStr>> f_GetBranchProtectionRulePatterns(CStr _Repository) override;
		TCFuture<void> f_ResolveBranchProtectionRuleIDs(CStr _Repository, TCOptional<CStr> _RuleID, CBranchProtectionRule _Rule) override;

		TCFuture<CRepositoryPermissions> f_GetRepositoryPermissions(CStr _Repository) override;
		TCFuture<CStr> f_GetCollaboratorPermission(CStr _Repository, CStr _User) override;
		TCFuture<void> f_AddRepositoryPermissions(CStr _Repository, CRepositoryPermissions _Permissions) override;
		TCFuture<void> f_RemoveRepositoryPermissions(CStr _Repository, TCSet<CStr> _Teams, TCSet<CStr> _Users) override;

		TCFuture<CRelease> f_CreateRelease(CStr _Repository, CCreateRelease _CreateRelease) override;
		TCFuture<TCOptional<CRelease>> f_GetRelease(CStr _Repository, CStr _ReleaseTag) override;
		TCFuture<void> f_DeleteRelease(NStr::CStr _Repository, NStr::CStr _ReleaseID) override;
		TCFuture<TCVector<CRelease>> f_GetReleases(CStr _Repository) override;

		TCFuture<CReleaseAsset> f_UploadReleaseAsset(CStr _Repository, CStr _ReleaseIdentifier, CUploadReleaseAsset _UploadRelease) override;
		TCFuture<void> f_DownloadReleaseAsset(CStr _Repository, CDownloadReleaseAsset _DownloadRelease) override;
		TCFuture<void> f_DownloadPublicReleaseAsset(CStr _Repository, CDownloadPublicReleaseAsset _DownloadRelease) override;
		TCFuture<void> f_DeleteReleaseAsset(CStr _Repository, NStr::CStr _Identifier) override;
		TCFuture<CStr> f_GetPublicReleaseAssetUrl(CStr _Repository, CStr _TagName, CStr _AssetName) override;

		TCFuture<TCMap<CStr, CGenericRuleset>> f_GetGenericRulesets(CStr _Repository) override;
		TCFuture<CGenericRuleset> f_PopulateGenericRulesetIDs(CStr _Repository, CGenericRuleset _Ruleset) override;
		TCFuture<void> f_UpdateGenericRuleset(CStr _Repository, CStr _ID, CGenericRuleset _Ruleset) override;
		TCFuture<CStr> f_CreateGenericRuleset(CStr _Repository, CGenericRuleset _Ruleset) override;
		TCFuture<void> f_DeleteGenericRuleset(CStr _Repository, CStr _ID) override;
		TCFuture<TCMap<CStr, CStr>> f_GetGenericRulesetNames(CStr _Repository) override;

		TCFuture<CActionsSettings> f_GetActionsSettings(NStr::CStr _Repository) override;
		TCFuture<void> f_UpdateActionsSettings(NStr::CStr _Repository, CActionsSettings _ActionsSettings) override;

		TCFuture<TCVector<CWorkflowRun>> f_GetWorkflowRuns(CStr _Repository, CStr _Workflow, CWorkflowRunFilter _Filter) override;
		TCFuture<TCVector<CWorkflowJob>> f_GetWorkflowRunJobs(CStr _Repository, uint64 _RunID, bool _bAllAttempts) override;
		TCFuture<CStr> f_GetWorkflowJobLog(CStr _Repository, uint64 _JobID, umint _MaxSize) override;
		TCFuture<CByteVector> f_GetFileContents(CStr _Repository, CStr _Path, CStr _Ref) override;

		TCFuture<TCVector<CPullRequest>> f_GetPullRequests(CStr _Repository, CPullRequestFilter _Filter) override;
		TCFuture<CPullRequest> f_GetPullRequest(CStr _Repository, uint64 _Number) override;
		TCFuture<TCVector<CPullRequestFeedback>> f_GetPullRequestFeedback(CStr _Repository, uint64 _Number, NTime::CTime _Since) override;
		TCFuture<TCVector<CPullRequestReview>> f_GetPullRequestReviews(CStr _Repository, uint64 _Number) override;
		TCFuture<CPullRequestReview> f_CreatePullRequestReview(CStr _Repository, uint64 _Number, CCreatePullRequestReview _Review) override;
		TCFuture<void> f_DismissPullRequestReview(CStr _Repository, uint64 _Number, uint64 _ReviewID, CStr _Message) override;
		TCFuture<TCVector<CPullRequestReviewThread>> f_GetPullRequestReviewThreads(CStr _Repository, uint64 _Number) override;
		TCFuture<void> f_ResolveReviewThread(CStr _ThreadID) override;
		TCFuture<CCommentEdits> f_GetCommentEdits(CStr _NodeID) override;
		TCFuture<uint64> f_ReplyToReviewComment(CStr _Repository, uint64 _Number, uint64 _CommentID, CStr _Body) override;
		TCFuture<TCVector<CPullRequestFile>> f_GetPullRequestFiles(CStr _Repository, uint64 _Number) override;

		TCFuture<TCVector<CIssueSearchResult>> f_SearchIssues(CIssueSearchFilter _Filter) override;
		TCFuture<TCVector<CIssueComment>> f_GetIssueComments(CStr _Repository, uint64 _Number, NTime::CTime _Since) override;
		TCFuture<CIssueComment> f_CreateIssueComment(CStr _Repository, uint64 _Number, CStr _Body) override;
		TCFuture<CIssueComment> f_UpdateIssueComment(CStr _Repository, uint64 _CommentID, CStr _Body) override;
		TCFuture<TCVector<CIssueEvent>> f_GetIssueEvents(CStr _Repository, uint64 _Number) override;
		TCFuture<void> f_CreateReaction(CStr _Repository, EReactionSubject _Subject, uint64 _ID, CStr _Content) override;

		TCFuture<ETeamMembershipState> f_GetTeamMembership(CStr _Organization, CStr _TeamSlug, CStr _User) override;
		TCFuture<TCVector<CApiRateLimitStatus>> f_GetApiRateLimits() override;
		TCFuture<CBranchRequirements> f_GetBranchRequirements(CStr _Repository, CStr _Branch) override;

		TCFuture<void> f_SetCommitStatus(CStr _Repository, CStr _Sha, CCommitStatus _Status) override;
		TCFuture<CCombinedStatus> f_GetCombinedStatus(CStr _Repository, CStr _Ref) override;
		TCFuture<TCVector<CCheckRun>> f_GetCheckRuns(CStr _Repository, CStr _Ref) override;

		TCFuture<CAccessToken> f_CreateRestrictedAccessToken(CRestrictedAccessTokenRequest _Request) override;

		static TCVector<CWorkflowRun> fs_ParseWorkflowRuns(CJsonSorted const &_Json);
		static TCVector<CWorkflowJob> fs_ParseWorkflowJobs(CJsonSorted const &_Json);
		static CPullRequest fs_ParsePullRequest(CJsonSorted const &_Json);
		static TCVector<CPullRequest> fs_ParsePullRequests(CJsonSorted const &_Json);
		static CStr fs_ParseCollaboratorPermission(CJsonSorted const &_Json);
		static CPullRequestReview fs_ParsePullRequestReview(CJsonSorted const &_Json);
		static TCVector<CPullRequestReview> fs_ParsePullRequestReviews(CJsonSorted const &_Json);
		static TCVector<CPullRequestReviewThread> fs_ParseReviewThreads(CJsonSorted const &_ReviewThreads);
		static NStorage::TCOptional<CCommentEdits> fs_ParseCommentEdits(CJsonSorted const &_Response);
		static TCVector<CPullRequestFile> fs_ParsePullRequestFiles(CJsonSorted const &_Json);
		static TCVector<CIssueSearchResult> fs_ParseIssueSearchResults(CJsonSorted const &_Json);
		static CIssueComment fs_ParseIssueComment(CJsonSorted const &_Json);
		static TCVector<CIssueComment> fs_ParseIssueComments(CJsonSorted const &_Json);
		static TCVector<CIssueEvent> fs_ParseIssueEvents(CJsonSorted const &_Json);
		static ETeamMembershipState fs_ParseTeamMembership(CJsonSorted const &_Json);
		static TCVector<CApiRateLimitStatus> fs_ParseApiRateLimits(CJsonSorted const &_Json);
		static void fs_ParseBranchProtection(CJsonSorted const &_Json, CBranchRequirements &o_Requirements);
		static void fs_ParseBranchRules(CJsonSorted const &_Json, CBranchRequirements &o_Requirements);
		static CCombinedStatus fs_ParseCombinedStatus(CJsonSorted const &_Json);
		static TCVector<CCheckRun> fs_ParseCheckRuns(CJsonSorted const &_Json);
		static CJsonSorted fs_CreatePullRequestReviewJson(CCreatePullRequestReview const &_Review);
		static CJsonSorted fs_RestrictedAccessTokenJson(CRestrictedAccessTokenRequest const &_Request);
		static CJsonSorted fs_CommitStatusJson(CCommitStatus const &_Status);
		static CStr fs_ReactionPath(CStr const &_Owner, CStr const &_Name, EReactionSubject _Subject, uint64 _ID);
		static CStr fs_FileContentsPath(CStr const &_Owner, CStr const &_Name, CStr const &_Path, CStr const &_Ref);
		static CGenericRuleset fs_ParseGenericRuleset(CJsonSorted const &_Json);
		static auto fs_ParseActionsSettings(CJsonSorted const &_Permissions, CJsonSorted const &_SelectedActions, CJsonSorted const &_LevelOfAccess, CJsonSorted const &_WorkflowPermissions)
			-> CActionsSettings
		;
		static CJsonSorted fs_GenericRulesetJson(CGenericRuleset const &_Ruleset);
		static auto fs_ParsePullRequestFeedback(CJsonSorted const &_Reviews, CJsonSorted const &_ReviewComments, CJsonSorted const &_IssueComments, NTime::CTime const &_Since)
			-> TCVector<CPullRequestFeedback>
		;

		static NTime::CTime fs_ParseTime(CStr const &_Time);
		static NTime::CTime fs_ParseHttpDate(CStr const &_Date);
		static CStr fs_CreateAppJwt(CStr const &_AppID, CSecureByteVector const &_PrivateKey, NTime::CTime const &_Now);
		static CStr fs_FallbackInstallationPath(CStr const &_Owner, CStr const &_Repository);
		static CExceptionPointer fs_CheckAccessTokenOwner(CStr const &_RequestOwner, CStr const &_InstallationOwner);
		static CExceptionPointer fs_CheckAccessTokenScope(bool _bScoped, CStr const &_InstallationTargetType);
		static CExceptionPointer fs_CheckAccessTokenPermissions(CJsonSorted const &_Permissions);
		static CStr fs_FormatTime(NTime::CTime const &_Time);

		static bool fs_MergeRestPage(CJsonSorted &o_Result, CJsonSorted &&_Page, CStr const &_PagedArrayMember, umint _MaxItems);
		static CStr fs_GetNextPageUrl(CStr const &_LinkHeader);
		static TCOptional<CGitHostingProviderRateLimit> fs_GetRateLimit(uint32 _StatusCode, TCMap<CStr, CStr, CCompareNoCase> const &_Headers, CStr const &_Body, NTime::CTime const &_Now);
		static auto fs_GetGraphQlRateLimit(TCMap<CStr, CStr, CCompareNoCase> const &_Headers, CStr const &_Body, NTime::CTime const &_Now) -> TCOptional<CGitHostingProviderRateLimit>;

	protected:
		enum class ERequestAuthorization : uint8
		{
			mc_AccessToken // fp_Request passes the Authorization header of the access token, which it renews when needed
			, mc_Caller    // The request authorizes itself
		};

		enum class ERequestApi : uint8
		{
			mc_Rest
			, mc_GraphQl // Also answers rate limits with 200
		};

		enum class ERequestIdempotency : uint8
		{
			mc_Idempotent // Sending it twice has the effect of sending it once, so a failed connection is retried
			, mc_NotIdempotent
		};

		using FSendRequest = NFunction::TCFunctionMovable<TCFuture<CHttpClientActor::CResult> (CStr const &_Authorization)>;

		virtual TCFuture<CHttpClientActor::CResult> fp_Request(uint32 _Points, ERequestAuthorization _Authorization, ERequestApi _Api, ERequestIdempotency _Idempotency, FSendRequest _fSend);
		static TCOptional<fp64> fsp_RateLimitWaitSeconds(CHttpClientActor::CResult const &_Result, umint _iAttempt, ERequestApi _Api);
		virtual auto fp_RestApi
			(
				CStr _Path
				, CStr _ErrorDescription
				, TCMap<CStr, CStr> _QueryParams = {}
				, uint32 _EmptyStatus = 0
				, uint32 _ExpectedStatus = 200
				, CStr _PagedArrayMember = {}
				, umint _MaxItems = 0
			)
			-> TCFuture<CJsonSorted>
		;
		virtual TCFuture<CJsonSorted> fp_GraphQlApi(CStr _Query, CJsonSorted _Variables);
		virtual TCFuture<CSecureByteVector> fp_ReadAppPrivateKeyFile(CStr _Path);

	private:
		struct CRepositorySlug
		{
			CStr m_Owner;
			CStr m_Name;
		};

		struct CRepositoryInvitation
		{
			CStr m_ID;
			CStr m_Role; // Role from the invitation response. Updates accept read, triage, write, maintain, moderate and admin.
		};

		struct CPreparedLogin
		{
			CStr m_Token;
			TCOptional<CAppLogin> m_AppLogin;
		};

		struct CCustomRepositoryRoleCache
		{
			CCustomRepositoryRoleCache();

			TCMap<CStr, CStr> m_NameToID;
			bool m_bCustomGotten = false;
		};

		struct CFieldTranslations
		{
			CStr const *f_GetMalterlibField(CStr const &_GitHubField) const;

			CFieldTranslationPair const *m_pFields = nullptr;
			umint m_nFields = 0;
		};

		template <umint t_nFields>
		struct TCFieldTranslations : public CFieldTranslations
		{
			constexpr TCFieldTranslations(CFieldTranslationPair const (&_Pairs)[t_nFields]);
		};

#ifdef DCompiler_MSVC_Workaround
		template <umint tf_nFields>
		static CFieldTranslations fsp_FieldTranslations(CFieldTranslationPair const (&_Pairs)[tf_nFields]);
#else
		template <TCFieldTranslations tf_Fields>
		static CFieldTranslations fsp_FieldTranslations();
#endif

		TCFuture<CJsonSorted> fp_RestApiPost(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, uint32 _ExpectedStatus = 201);
		TCFuture<CJsonSorted> fp_RestApiPatch(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, uint32 _ExpectedStatus = 200);
		auto fp_RestApiPut(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, TCSet<uint32> _ExpectedStatuses = {204}) -> TCFuture<void>;
		TCFuture<void> fp_RestApiDelete(CStr _Path, CStr _ErrorDescription, uint32 _ExpectedStatus = 204);

		auto fp_RestApiUploadFile(CStr _Path, TCActorFunctor<TCFuture<CByteVector> (umint _nBytes)> _fReadData, uint64 _DataSize, CStr _ErrorDescription, uint32 _ExpectedStatus = 201)
			-> TCFuture<CJsonSorted>
		;
		auto fp_RestApiDownloadFile
			(
				CStr _Path
				, TCActorFunctor<TCFuture<void> (CByteVector _Data)> _fWriteData
				, CStr _ErrorDescription
				, uint32 _ExpectedStatus = 200
				, CStr _Accept = "application/octet-stream"
			)
			-> TCFuture<void>
		;
		TCFuture<void> fp_PublicDownloadFile(CStr _Url, TCActorFunctor<TCFuture<void> (CByteVector _Data)> _fWriteData, CStr _ErrorDescription, uint32 _ExpectedStatus = 200);

		TCFuture<CJsonSorted> fp_GetBranchProtectionRuleNodes(CStr _Repository, CStr _Query);
		TCFuture<CJsonSorted> fp_PopulateGraphQl_BranchProtectionRule(CStr _Organization, CBranchProtectionRule _Rule);
		TCFuture<CJsonSorted> fp_BranchProtectionRuleInput(CStr _Repository, TCOptional<CStr> _RuleID, CBranchProtectionRule _Rule);
		TCFuture<CGenericRuleset> fp_ResolveGenericRulesetIDs(CStr _Organization, CGenericRuleset _Ruleset);

		template <typename tf_CActor>
		TCFuture<CStr> fp_GetActorIDGeneric(CStr _Organization, tf_CActor _Actor, bool _bGraphQL, TCSharedPointer<CCustomRepositoryRoleCache> _pRoleCache);
		TCFuture<CStr> fp_GetActorID(CStr _Organization, CGitActor _Actor, bool _bGraphQL, TCSharedPointer<CCustomRepositoryRoleCache> _pRoleCache);
		TCFuture<CStr> fp_GetActorID(CStr _Organization, CGenericRuleGitActor _Actor, bool _bGraphQL, TCSharedPointer<CCustomRepositoryRoleCache> _pRoleCache);
		TCFuture<CStr> fp_GetAppID(CApp _App, bool _bGraphQL);
		TCFuture<CStr> fp_GetRepositoryID(CStr _Repository, bool _bGraphQL);

		TCFuture<CRepositorySlug> fp_SplitRepositorySlug(CStr _Repository);
		TCFuture<TCMap<CStr, CRepositoryInvitation>> fp_GetRepositoryInvitations(CStr _Repository);

		static CStr fsp_GetJsonString(CJsonSorted const &_Json, CStr const &_Member);
		static uint64 fsp_GetJsonUnsigned(CJsonSorted const &_Json, CStr const &_Member);
		static bool fsp_GetJsonBool(CJsonSorted const &_Json, CStr const &_Member);
		static NTime::CTime fsp_GetJsonTime(CJsonSorted const &_Json, CStr const &_Member);
		static CStr fsp_GetJsonUserLogin(CJsonSorted const &_Json);
		static TCOptional<TCVector<CGitActor>> fsp_ParseActorList(CJsonSorted const *_pJson);
		static CJsonSorted::CArray const &fsp_GetJsonArray(CJsonSorted const &_Json, CStr const &_Member);

		static CWorkflowRun fsp_ParseWorkflowRun(CJsonSorted const &_Json);
		static CWorkflowJob fsp_ParseWorkflowJob(CJsonSorted const &_Json);
		static CPullRequestFeedback fsp_ParsePullRequestFeedbackItem(CJsonSorted const &_Json, EPullRequestFeedbackKind _Kind);
		TCFuture<CPreparedLogin> fp_PrepareLogin(CEJsonSorted _LoginDetails);
		TCFuture<CAccessToken> fp_EnsureAccessToken();
		TCFuture<void> fp_RenewAccessToken();
		TCFuture<CJsonSorted> fp_AppApi(CHttpClientActor::EMethod _Method, CStr _Path, CStr _ErrorDescription, uint32 _ExpectedStatus, CJsonSorted _PostBody = {});
		TCFuture<CStr> fp_InstallationID(CStr _FallbackOwner, CStr _FallbackRepository);
		TCFuture<CStr> fp_InstallationOwner();
		TCFuture<CLoginInstallation> fp_LookUpLoginInstallation();
		TCFuture<void> fp_CheckLoginInstallationScope(bool _bScoped);
		TCFuture<CUser> fp_GetAppUser();
		TCFuture<TCMap<CStr, CStr>> fp_GetRestHeaders();
		static TCMap<CStr, CStr> fsp_GetPublicRestHeaders();
		static TCMap<CStr, CStr> fsp_WithAuthorization(TCMap<CStr, CStr> const &_Headers, CStr const &_Authorization);
		CExceptionPointer fp_GetRestError(CStr const &_Description, CHttpClientActor::CResult const &_Result, CFieldTranslations const &_FieldTranslation);

		// GitHub's API answers within seconds, so a request that gets almost nothing for this long has stalled and would otherwise wait forever
		static constexpr fp64 mcp_StallTimeout = 120.0;
		static constexpr umint mcp_MaxAttempts = 5;
		static constexpr fp64 mcp_MaxRateLimitWaitSeconds = 300.0;   // A rate limit that resets later than this fails the request
		static constexpr fp64 mcp_RateLimitResetMarginSeconds = 1.0; // Doubled for each further attempt
		static constexpr umint mcp_MaxConnectionAttempts = 3;
		static constexpr fp64 mcp_ConnectionRetrySeconds = 1.0;      // Doubled for each further attempt
		// A token that expires sooner than this is renewed before a request is sent with it: a minute more than mcp_StallTimeout, which
		// the request can take to connect
		static constexpr fp64 mcp_TokenSendMarginSeconds = 180.0;

		TCActor<CHttpClientActor> mp_HttpClientActor{fg_Construct(CHttpClientActor::CCertificateConfig{}, mcp_StallTimeout)};
		CStr mp_Token;
		uint64 mp_LoginGeneration = 0;                                      // Invalidates token renewals when the current login attempt completes.
		uint64 mp_LoginAttempts = 0;                                        // Identifies the latest login attempt across key file reads.
		TCOptional<CAppLogin> mp_AppLogin;
		TCOptional<TCVector<TCPromise<void>>> mp_AccessTokenRenewalWaiters; // Set while a renewal runs, with the calls waiting for it
		uint64 mp_AccessTokenRenewalLoginGeneration = 0;                    // The login generation of the running renewal
	};
}

#include "Malterlib_Git_HostingProvider_GitHub.hpp"
