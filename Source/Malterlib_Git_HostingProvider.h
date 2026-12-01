// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Concurrency/ConcurrencyManager>
#include <Mib/Concurrency/DistributedActorTrustManager>
#include <Mib/Core/RuntimeType>
#include <Mib/Time/Time>
#include <Mib/Web/HttpClient>

namespace NMib::NGit
{
	enum class EGitHostingProviderErrorCode : uint32
	{
		mc_None
		, mc_ResourceDoesNotExist
		, mc_ResourceAlreadyExists
		, mc_MissingRequiredParameter
		, mc_InvalidParameter
		, mc_ParametersInvalid
		, mc_Custom
	};

	struct CGitHostingProviderError
	{
		template <typename tf_CStream>
		void f_Stream(tf_CStream &_Stream);

		template <typename tf_CStr>
		void f_Format(tf_CStr &o_String) const;

		NStr::CStr m_Resource;
		NStr::CStr m_Field;
		NStr::CStr m_Message;
		EGitHostingProviderErrorCode m_Code = EGitHostingProviderErrorCode::mc_None;
	};

	struct CGitHostingProviderRateLimit
	{
		template <typename tf_CStream>
		void f_Stream(tf_CStream &_Stream);

		NTime::CTime m_ResetTime; // Invalid when the response did not say when the limit resets
		NStorage::TCOptional<uint64> m_Remaining;
		NStorage::TCOptional<uint64> m_RetryAfterSeconds;
	};

	struct CGitHostingProviderExceptionData : public NWeb::CHttpClientRequestExceptionData
	{
		template <typename tf_CStream>
		void f_Stream(tf_CStream &_Stream);

		bool f_HasError(NStr::CStr const &_Field, EGitHostingProviderErrorCode _ErrorCode, NStr::CStr const &_Resource = {}, NStr::CStr const &_Message = {}) const;

		static constexpr uint32 mc_StreamVersion = 1; // 1: m_RateLimit

		NStr::CStr m_GitRawError;
		NContainer::TCVector<CGitHostingProviderError> m_GitErrors;
		NStorage::TCOptional<CGitHostingProviderRateLimit> m_RateLimit; // Set when the provider rejected the request because a rate limit was exceeded
	};

	DMibImpErrorSpecificClassDefine(CGitHostingProviderException, NMib::NException::CException, CGitHostingProviderExceptionData);

#define DMibErrorGitHostingProvider(d_Description, d_Specific) DMibImpErrorSpecific(NMib::NGit::CGitHostingProviderException, d_Description, d_Specific)
#define DMibErrorInstanceGitHostingProvider(d_Description, d_Specific) DMibImpExceptionInstanceSpecific(NMib::NGit::CGitHostingProviderException, d_Description, d_Specific)

	struct CGitHostingProvider;

	struct ICGitHostingProviderFactory
	{
		virtual ~ICGitHostingProviderFactory() = default;
		virtual NConcurrency::TCActor<CGitHostingProvider> operator () () = 0;
	};

	struct CGitHostingProvider : public NConcurrency::CActor
	{
		struct CHostingProviderDescription
		{
			NStr::CStr m_Name;
			NStr::CStr m_ClassName;
		};

		struct CUser
		{
			COrdering_Partial operator <=> (CUser const &_Right) const noexcept;
			bool operator == (CUser const &_Right) const noexcept;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_Login;
			NStr::CStr m_ID;
			NStr::CStr m_Name;
		};

		struct CApp
		{
			COrdering_Partial operator <=> (CApp const &_Right) const noexcept;
			bool operator == (CApp const &_Right) const noexcept;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_Slug;
			NStr::CStr m_ID;
			NStr::CStr m_Name;
		};

		struct CTeam
		{
			COrdering_Partial operator <=> (CTeam const &_Right) const noexcept;
			bool operator == (CTeam const &_Right) const noexcept;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_Slug;
			NStr::CStr m_ID;
			NStr::CStr m_Name;
		};

		struct CRepositoryReference
		{
			COrdering_Partial operator <=> (CRepositoryReference const &_Right) const noexcept;
			bool operator == (CRepositoryReference const &_Right) const noexcept;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_Slug;
			NStr::CStr m_ID;
		};

		struct CRepositoryRole
		{
			COrdering_Partial operator <=> (CRepositoryRole const &_Right) const noexcept;
			bool operator == (CRepositoryRole const &_Right) const noexcept;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_ID;
			NStr::CStr m_Name;
		};

		struct COrganizationAdmin
		{
			auto operator <=> (COrganizationAdmin const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		/// The bypass applies to all deploy keys of the repository.
		struct CDeployKey
		{
			auto operator <=> (CDeployKey const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CRequiredStatusCheck
		{
			auto operator <=> (CRequiredStatusCheck const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStr::CStr m_Context;
			NStorage::TCOptional<CApp> m_App;
		};

		using CGitActor = NStorage::TCVariant<CUser, CTeam, CApp>;
		using CGenericRuleGitActor = NStorage::TCVariant<CTeam, CApp, CRepositoryRole, COrganizationAdmin, CUser, CDeployKey>;

		struct CBranchProtectionRule
		{
			bool f_IsUpdated(CBranchProtectionRule const &_Wanted, NStr::CStr &o_UpdateValues) const;

			NStorage::TCOptional<NStr::CStr> m_Pattern;
			NStorage::TCOptional<NStr::CStr> m_Creator;

			NStorage::TCOptional<NContainer::TCVector<CGitActor>> m_PushAllowances;
			NStorage::TCOptional<NContainer::TCVector<CGitActor>> m_ReviewDismissalAllowances;
			NStorage::TCOptional<NContainer::TCVector<CGitActor>> m_BypassForcePushAllowances;
			NStorage::TCOptional<NContainer::TCVector<CGitActor>> m_BypassPullRequestAllowances;

			NStorage::TCOptional<NContainer::TCVector<NStr::CStr>> m_RequiredStatusCheckContexts;
			NStorage::TCOptional<NContainer::TCVector<CRequiredStatusCheck>> m_RequiredStatusChecks;

			NStorage::TCOptional<uint32> m_RequiredApprovingReviewCount;

			NStorage::TCOptional<bool> m_AllowsForcePushes;
			NStorage::TCOptional<bool> m_AllowsDeletions;
			NStorage::TCOptional<bool> m_BlocksCreations;
			NStorage::TCOptional<bool> m_DismissesStaleReviews;
			NStorage::TCOptional<bool> m_IsAdminEnforced;
			NStorage::TCOptional<bool> m_RequiresApprovingReviews;
			NStorage::TCOptional<bool> m_RequiresCodeOwnerReviews;
			NStorage::TCOptional<bool> m_RequiresCommitSignatures;
			NStorage::TCOptional<bool> m_RequiresConversationResolution;
			NStorage::TCOptional<bool> m_RequiresLinearHistory;
			NStorage::TCOptional<bool> m_RequiresStatusChecks;
			NStorage::TCOptional<bool> m_RequiresStrictStatusChecks;
			NStorage::TCOptional<bool> m_RestrictsPushes;
			NStorage::TCOptional<bool> m_RestrictsReviewDismissals;
		};

		enum class EGenericRuleTarget : uint8
		{
			mc_Branch
			, mc_Tag
		};

		enum class EGenericRuleEnforcement : uint8
		{
			mc_Disabled
			, mc_Active
			, mc_Evaluate
		};

		enum class EGenericRuleBypassMode : uint8
		{
			mc_Always
			, mc_PullRequest
		};

		enum class EGenericRuleMergeMethod : uint8
		{
			mc_Merge
			, mc_Squash
			, mc_Rebase
		};

		enum class EStringMatchOperator : uint8
		{
			mc_StartsWith
			, mc_EndsWith
			, mc_Contains
			, mc_Regex
		};

		enum class EAllowedActions : uint8
		{
			mc_All
			, mc_LocalOnly
			, mc_Selected
		};

		enum class EActionsAccessOutsideOfRepository : uint8
		{
			mc_None
			, mc_User
			, mc_Organization
		};

		enum class EActionsWorkflowPermissions : uint8
		{
			mc_Read
			, mc_Write
		};

		struct CGenericRuleBypassActor
		{
			auto operator <=> (CGenericRuleBypassActor const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CGenericRuleGitActor m_Actor;
			EGenericRuleBypassMode m_BypassMode = EGenericRuleBypassMode::mc_Always;
		};

		struct CGenericRule_Creation
		{
			auto operator <=> (CGenericRule_Creation const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CGenericRule_Update
		{
			auto operator <=> (CGenericRule_Update const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			bool m_bAllowFetchAndMerge = false;
		};

		struct CGenericRule_Deletion
		{
			auto operator <=> (CGenericRule_Deletion const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CGenericRule_LinearHistory
		{
			auto operator <=> (CGenericRule_LinearHistory const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CGenericRule_Deployments
		{
			auto operator <=> (CGenericRule_Deployments const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NContainer::TCVector<NStr::CStr> m_RequiredDeploymentEnvironments;
		};

		struct CGenericRule_Signatures
		{
			auto operator <=> (CGenericRule_Signatures const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CGenericRule_PullRequest
		{
			auto operator <=> (CGenericRule_PullRequest const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStorage::TCOptional<NContainer::TCVector<EGenericRuleMergeMethod>> m_AllowedMergeMethods; // Unset uses GitHub's default on create or keeps the current methods on update.
			uint8 m_RequiredApprovingReviewCount = 0;
			bool m_bDismissStaleReviewsOnPush = false;
			bool m_bRequireCodeOwnerReview = false;
			bool m_bRequireLastPushApproval = false;
			bool m_bRequireReviewThreadResolution = false;
		};

		struct CGenericRule_StatusChecks
		{
			struct CRequiredStatusCheck
			{
				auto operator <=> (CRequiredStatusCheck const &_Right) const noexcept = default;
				template <typename tf_CStr>
				void f_Format(tf_CStr &o_Str) const;

				NStr::CStr m_Context;
				NStorage::TCOptional<CApp> m_App;
			};

			auto operator <=> (CGenericRule_StatusChecks const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NContainer::TCVector<CRequiredStatusCheck> m_RequiredStatusChecks;
			bool m_bPullRequestsMustBeTestedWithLatestCode = false;
		};

		struct CGenericRule_FastForwardOnly
		{
			auto operator <=> (CGenericRule_FastForwardOnly const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CStringMatch
		{
			auto operator <=> (CStringMatch const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NStorage::TCOptional<NStr::CStr> m_Name;
			NStorage::TCOptional<bool> m_Negate;
			NStr::CStr m_Pattern;
			EStringMatchOperator m_Operator = EStringMatchOperator::mc_Contains;
		};

		struct CGenericRule_CommitMessage
		{
			auto operator <=> (CGenericRule_CommitMessage const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CStringMatch m_StringMatch;
		};

		struct CGenericRule_CommitAuthorEmail
		{
			auto operator <=> (CGenericRule_CommitAuthorEmail const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CStringMatch m_StringMatch;
		};

		struct CGenericRule_CommitterEmail
		{
			auto operator <=> (CGenericRule_CommitterEmail const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CStringMatch m_StringMatch;
		};

		struct CGenericRule_BranchName
		{
			auto operator <=> (CGenericRule_BranchName const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CStringMatch m_StringMatch;
		};

		struct CGenericRule_TagName
		{
			auto operator <=> (CGenericRule_TagName const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			CStringMatch m_StringMatch;
		};

		struct CGenericRule_Workflow
		{
			struct CRequiredWorkflow
			{
				auto operator <=> (CRequiredWorkflow const &_Right) const noexcept = default;

				template <typename tf_CStr>
				void f_Format(tf_CStr &o_Str) const;

				NStr::CStr m_Path;
				CRepositoryReference m_WorkflowRepository;
				NStorage::TCOptional<NStr::CStr> m_Ref;
				NStorage::TCOptional<NStr::CStr> m_Sha;
			};

			auto operator <=> (CGenericRule_Workflow const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			NContainer::TCVector<CRequiredWorkflow> m_Workflows;
		};

		using CGenericRule = NStorage::TCVariant
			<
				CGenericRule_Creation
				, CGenericRule_Update
				, CGenericRule_Deletion
				, CGenericRule_LinearHistory
				, CGenericRule_Deployments
				, CGenericRule_Signatures
				, CGenericRule_PullRequest
				, CGenericRule_StatusChecks
				, CGenericRule_FastForwardOnly
				, CGenericRule_CommitMessage
				, CGenericRule_CommitAuthorEmail
				, CGenericRule_CommitterEmail
				, CGenericRule_BranchName
				, CGenericRule_TagName
				, CGenericRule_Workflow
			>
		;

		/// Raw provider rules and parameters preserved when an update replaces the rule list.
		struct CGenericRulesetUnmodelled
		{
			auto operator <=> (CGenericRulesetUnmodelled const &_Right) const noexcept = default;

			bool f_IsEmpty() const;
			NStr::CStr f_GetDescription() const;

			NContainer::TCMap<NStr::CStr, NEncoding::CJsonSorted> m_Rules;          // Full JSON for unmodelled rules, keyed by provider rule type.
			NContainer::TCMap<NStr::CStr, NEncoding::CJsonSorted> m_RuleParameters; // Unmodelled parameter fields, keyed by the rule's provider type.
		};

		struct CGenericRuleset
		{
			auto operator <=> (CGenericRuleset const &_Right) const noexcept = default;
			bool f_IsUpdated(CGenericRuleset const &_Wanted, NStr::CStr &o_UpdateValues) const;

			NStorage::TCOptional<NStr::CStr> m_Name;
			NStorage::TCOptional<NContainer::TCVector<CGenericRuleBypassActor>> m_BypassActors;
			NStorage::TCOptional<NContainer::TCVector<NStr::CStr>> m_IncludeRefNames;
			NStorage::TCOptional<NContainer::TCVector<NStr::CStr>> m_ExcludeRefNames;
			NStorage::TCOptional<NContainer::TCVector<CGenericRule>> m_Rules;
			NStorage::TCOptional<EGenericRuleTarget> m_Target;
			NStorage::TCOptional<EGenericRuleEnforcement> m_Enforcement;
			CGenericRulesetUnmodelled m_Unmodelled;
			NContainer::TCVector<NStr::CStr> m_UnmanageableReasons; // Settings that prevent a lossless update.
		};

		struct CRepositoryPermissions
		{
			NContainer::TCMap<NStr::CStr, NStr::CStr> m_TeamPermissions;
			NContainer::TCMap<NStr::CStr, NStr::CStr> m_UserPermissions;
		};

		struct CRepository
		{
			enum class ESquashMergeCommitTitle : uint32
			{
				mc_PrTitle
				, mc_CommitOrPrTitle
			};

			enum class ESquashMergeCommitMessage : uint32
			{
				mc_PrBody
				, mc_CommitMessages
				, mc_Blank
			};

			enum class EMergeCommitTitle : uint32
			{
				mc_PrTitle
				, mc_MergeMessage
			};

			enum class EMergeCommitMessage : uint32
			{
				mc_PrBody
				, mc_PrTitle
				, mc_Blank
			};

			bool f_IsUpdated(CRepository const &_Wanted, NStr::CStr &o_UpdateValues) const;

			NStorage::TCOptional<NStr::CStr> m_Name;
			NStorage::TCOptional<NStr::CStr> m_Description;
			NStorage::TCOptional<NStr::CStr> m_Homepage;
			NStorage::TCOptional<NStr::CStr> m_DefaultBranch;
			NStorage::TCOptional<bool> m_IsPrivate;
			NStorage::TCOptional<bool> m_IsTemplate;
			NStorage::TCOptional<bool> m_HasIssues;
			NStorage::TCOptional<bool> m_HasProjects;
			NStorage::TCOptional<bool> m_HasWiki;
			NStorage::TCOptional<bool> m_HasDiscussions;
			NStorage::TCOptional<bool> m_HasDownloads;
			NStorage::TCOptional<bool> m_AllowForking;
			NStorage::TCOptional<bool> m_AllowSquashMerge;
			NStorage::TCOptional<bool> m_AllowMergeCommit;
			NStorage::TCOptional<bool> m_AllowRebaseMerge;
			NStorage::TCOptional<bool> m_AllowAutoMerge;
			NStorage::TCOptional<bool> m_AllowUpdateBranch;
			NStorage::TCOptional<bool> m_WebCommitSignoffRequired;
			NStorage::TCOptional<bool> m_DeleteBranchOnMerge;
			NStorage::TCOptional<bool> m_UseSquashPrTitleAsDefault;
			NStorage::TCOptional<bool> m_Archived;

			NStorage::TCOptional<ESquashMergeCommitTitle> m_SquashMergeCommitTitle;
			NStorage::TCOptional<ESquashMergeCommitMessage> m_SquashMergeCommitMessage;
			NStorage::TCOptional<EMergeCommitTitle> m_MergeCommitTitle;
			NStorage::TCOptional<EMergeCommitMessage> m_MergeCommitMessage;

			NStorage::TCOptional<bool> m_Security_AdvancedEnable;
			NStorage::TCOptional<bool> m_Security_SecretScanning;
			NStorage::TCOptional<bool> m_Security_SecretScanningPushProtection;

			NStorage::TCOptional<NContainer::TCMap<NStr::CStr, NStorage::TCOptional<NStr::CStr>>> m_CustomProperties;
		};

		struct CRepositoryStats
		{
			uint32 m_ForksCount = 0;
			uint32 m_StargazersCount = 0;
			uint32 m_WatchersCount = 0;
			uint32 m_OpenIssuesCount = 0;
			uint32 m_SubscribersCount = 0;
			uint32 m_NetworkCount = 0;
			uint32 m_SizeKiloBytes = 0;
		};

		struct CGetRepository : public CRepository
		{
			NStorage::TCOptional<NStr::CStr> m_ForkedFromRepository;
			NStorage::TCOptional<NStr::CStr> m_Language;
			NStr::CStr m_CloneUrl; // HTTPS clone URL, empty when the provider supplies none
			CRepositoryStats m_Stats;
			bool m_bHasPages = false;
			bool m_bDisabled = false;
		};

		struct CCreateRepository : public CRepository
		{
			NStorage::TCOptional<NStr::CStr> m_Organization;
			NStorage::TCOptional<NStr::CStr> m_LicenseTemplate;
			NStorage::TCOptional<NStr::CStr> m_GitIgnoreTemplate;
			NStorage::TCOptional<bool> m_AutoInit;
		};

		struct CForkRepository
		{
			NStorage::TCOptional<NStr::CStr> m_Organization;
			NStr::CStr m_Name;
			bool m_bDefaultBranchOnly = true;
		};

		struct CReleaseAsset
		{
			NStr::CStr m_Identifier;
			NStr::CStr m_ContentType;
			NStr::CStr m_Name;
			NStr::CStr m_Label;
			NStr::CStr m_State;
			NStr::CStr m_DownloadUrl;
			NStr::CStr m_Uploader; // The login of the user or bot that uploaded the asset
			uint64 m_Size = 0;
			uint64 m_DownloadCount = 0;
		};

		struct CRelease
		{
			NStr::CStr m_Identifier;
			NStr::CStr m_TagName;
			NContainer::TCVector<CReleaseAsset> m_Assets;
			NStr::CStr m_Name;
			NStorage::TCOptional<NStr::CStr> m_Description;
			NStr::CStr m_TargetReference;
			bool m_bPublished = false;
			bool m_bPreRelease = false;
		};

		struct CCreateRelease
		{
			NStr::CStr m_TagName;
			NStorage::TCOptional<NStr::CStr> m_Name;
			NStorage::TCOptional<NStr::CStr> m_Description;
			NStorage::TCOptional<NStr::CStr> m_TargetReference;
			NStorage::TCOptional<bool> m_Published;
			NStorage::TCOptional<bool> m_PreRelease;
			NStorage::TCOptional<bool> m_GenerateReleaseNotes;
			NStorage::TCOptional<bool> m_MakeLatest;
		};

		struct CUploadReleaseAsset
		{
			NStr::CStr m_Name;
			NStorage::TCOptional<NStr::CStr> m_Label;
			uint64 m_AssetSize = 0;
			NConcurrency::TCActorFunctor<NConcurrency::TCFuture<NContainer::CByteVector> (umint _nBytes)> m_fReadData;
		};

		struct CDownloadPublicReleaseAsset
		{
			NStr::CStr m_Url;
			NConcurrency::TCActorFunctor<NConcurrency::TCFuture<void> (NContainer::CByteVector _Data)> m_fWriteData;
		};

		struct CDownloadReleaseAsset
		{
			NStr::CStr m_Identifier;
			NConcurrency::TCActorFunctor<NConcurrency::TCFuture<void> (NContainer::CByteVector _Data)> m_fWriteData;
		};

		struct CAllowedAction_All
		{
			auto operator <=> (CAllowedAction_All const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CAllowedAction_LocalOnly
		{
			auto operator <=> (CAllowedAction_LocalOnly const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;
		};

		struct CAllowedAction_Selected
		{
			auto operator <=> (CAllowedAction_Selected const &_Right) const noexcept = default;

			template <typename tf_CStr>
			void f_Format(tf_CStr &o_Str) const;

			bool m_bGithubOwnedAllowed = true;
			bool m_bVerifiedAllowed = true;
			NContainer::TCVector<NStr::CStr> m_PatternsAllowed;
		};

		using CAllowedActions = NStorage::TCStreamableVariant
			<
				EAllowedActions
				, NStorage::TCMember<CAllowedAction_All, EAllowedActions::mc_All>
				, NStorage::TCMember<CAllowedAction_LocalOnly, EAllowedActions::mc_LocalOnly>
				, NStorage::TCMember<CAllowedAction_Selected, EAllowedActions::mc_Selected>
			>
		;

		struct CActionsSettings
		{
			bool f_IsUpdated(CActionsSettings const &_Wanted, NStr::CStr &o_UpdateValues) const;

			NStorage::TCOptional<bool> m_ActionsEnabled;
			NStorage::TCOptional<CAllowedActions> m_AllowedActions;
			NStorage::TCOptional<EActionsAccessOutsideOfRepository> m_AccessOutsideOfRepository;
			NStorage::TCOptional<EActionsWorkflowPermissions> m_DefaultPermissions;
			NStorage::TCOptional<bool> m_CanApprovePullRequestReviews;
		};

		struct CWorkflowRunFilter
		{
			NStr::CStr m_Branch;
			NStr::CStr m_Event;
			NStr::CStr m_Status;   // Empty lists runs in every status
			NStr::CStr m_HeadSha;
			umint m_MaxRuns = 100; // Stops paging once reached, 0 pages through every run
		};

		struct CWorkflowRun
		{
			uint64 m_ID = 0;
			uint32 m_RunAttempt = 0;
			NStr::CStr m_Name;
			NStr::CStr m_Event;
			NStr::CStr m_HeadBranch;
			NStr::CStr m_HeadSha;
			NStr::CStr m_Status;
			NStr::CStr m_Conclusion; // Empty until the run has completed
			NStr::CStr m_HtmlUrl;
			NTime::CTime m_CreatedAt;
			NTime::CTime m_UpdatedAt;
		};

		struct CWorkflowStep
		{
			uint32 m_Number = 0;
			NStr::CStr m_Name;
			NStr::CStr m_Status;
			NStr::CStr m_Conclusion; // Empty until the step has completed
		};

		struct CWorkflowJob
		{
			uint64 m_ID = 0;
			uint64 m_RunID = 0;
			uint32 m_RunAttempt = 0;
			NStr::CStr m_Name;
			NStr::CStr m_Status;
			NStr::CStr m_Conclusion;    // Empty until the job has completed
			NStr::CStr m_HtmlUrl;
			NStr::CStr m_HeadSha;
			NTime::CTime m_StartedAt;
			NTime::CTime m_CompletedAt; // Invalid until the job has completed
			NContainer::TCVector<CWorkflowStep> m_Steps;
		};

		struct CPullRequestFilter
		{
			NStr::CStr m_State = "open"; // open, closed or all
			NStr::CStr m_Head;           // owner:branch
			NStr::CStr m_Base;
		};

		struct CPullRequest
		{
			uint64 m_Number = 0;
			NStr::CStr m_Title;
			NStr::CStr m_Body;
			NStr::CStr m_State;
			bool m_bDraft = false;
			bool m_bMerged = false;
			NStr::CStr m_MergeCommitSha; // For a merged pull request: the commit that merged it, which is its head when its head was pushed to the base
			NStr::CStr m_HeadRef;
			NStr::CStr m_HeadSha;
			NStr::CStr m_HeadRepository; // owner/name of the repository the head branch is in; a fork's for a pull request from a fork
			NStr::CStr m_BaseRef;
			NStr::CStr m_User;
			NStr::CStr m_HtmlUrl;
			NContainer::TCSet<NStr::CStr> m_Labels;
			NTime::CTime m_CreatedAt;
			NTime::CTime m_UpdatedAt;
		};

		enum class EPullRequestFeedbackKind : uint8
		{
			mc_Review          // m_State is APPROVED, CHANGES_REQUESTED, COMMENTED or DISMISSED
			, mc_ReviewComment // Inline on a file and line
			, mc_IssueComment  // The pull request conversation
		};

		struct CPullRequestFeedback
		{
			EPullRequestFeedbackKind m_Kind = EPullRequestFeedbackKind::mc_IssueComment;
			uint64 m_ID = 0;
			NStr::CStr m_NodeID;            // Unique across issue comments, review comments and reviews, whose numeric IDs can collide
			NStr::CStr m_CommitID;          // Reviews and review comments: the head commit the review was written on
			uint64 m_ReviewID = 0;          // The review an inline comment belongs to; a review's own ID for reviews
			uint64 m_InReplyToID = 0;
			NStr::CStr m_User;
			NStr::CStr m_AuthorAssociation; // OWNER, MEMBER, COLLABORATOR, CONTRIBUTOR, NONE, ...
			NStr::CStr m_State;
			NStr::CStr m_Body;
			NStr::CStr m_Path;
			uint32 m_Line = 0;
			NStr::CStr m_HtmlUrl;
			NTime::CTime m_CreatedAt;       // Submission time for reviews
			NTime::CTime m_UpdatedAt;
		};

		struct CAccessToken
		{
			NStr::CStr m_Token;     // Secret
			NTime::CTime m_Expires; // Invalid for a token that doesn't expire on its own
		};

		struct CCreateAccessToken
		{
			// If the login selects an installation, leave this empty or match its account login. Otherwise use the first repository's owner or the organization if the list is empty.
			NStr::CStr m_Owner;
			NContainer::TCVector<NStr::CStr> m_Repositories; // Use unqualified names. An empty list keeps all installation repositories in scope.
			NEncoding::CJsonSorted m_Permissions;            // Map permission names to level strings. An unset value keeps the permissions granted to the installation.
		};

		/// An installation token restricted to a subset of the installation's permissions and repositories
		struct CRestrictedAccessTokenRequest
		{
			NContainer::TCMap<NStr::CStr, NStr::CStr> m_Permissions; // Such as {"contents", "read"}; empty for the installation's own
			NContainer::TCVector<NStr::CStr> m_Repositories;         // Repository names without the owner; empty for every repository of the installation
		};

		/// How much of one of the provider's API rate limits is left
		struct CApiRateLimitStatus
		{
			NStr::CStr m_Resource; // core, graphql, search, ...
			uint64 m_Limit = 0;
			uint64 m_Remaining = 0;
			NTime::CTime m_ResetTime;
		};

		enum class ETeamMembershipState : uint8
		{
			mc_None // Not a member, or the team doesn't exist
			, mc_Pending
			, mc_Active
		};

		struct CIssueSearchFilter
		{
			NStr::CStr m_Query;      // GitHub's search syntax, such as "org:Malterlib is:pr updated:>=2026-10-12T20:00:00Z"
			umint m_MaxItems = 1000; // GitHub returns at most 1000 results for one query
		};

		struct CIssueSearchResult
		{
			NStr::CStr m_Repository; // owner/name
			uint64 m_Number = 0;
			bool m_bPullRequest = false;
			NStr::CStr m_State;
			NStr::CStr m_User;
			NTime::CTime m_CreatedAt;
			NTime::CTime m_UpdatedAt;
		};

		struct CIssueComment
		{
			uint64 m_ID = 0;
			NStr::CStr m_NodeID;
			NStr::CStr m_User;
			NStr::CStr m_Body;
			NStr::CStr m_HtmlUrl;
			NTime::CTime m_CreatedAt;
			NTime::CTime m_UpdatedAt;
		};

		struct CIssueEvent
		{
			uint64 m_ID = 0;
			NStr::CStr m_Event; // Such as reopened, closed, head_ref_force_pushed
			NStr::CStr m_Actor;
			NTime::CTime m_CreatedAt;
		};

		enum class EReactionSubject : uint8
		{
			mc_IssueComment
			, mc_ReviewComment
			, mc_Issue
		};

		struct CPullRequestReviewComment
		{
			NStr::CStr m_Path;
			uint32 m_Line = 0;           // The last line of the comment in the head commit's file
			uint32 m_StartLine = 0;      // The first line of a comment over several lines; 0 for one line
			NStr::CStr m_Side = "RIGHT"; // RIGHT for the head commit's lines, LEFT for the base's
			NStr::CStr m_Body;
		};

		struct CCreatePullRequestReview
		{
			NStr::CStr m_CommitID; // The head the review is for; GitHub places the comments on its lines
			NStr::CStr m_Event;    // APPROVE, REQUEST_CHANGES or COMMENT
			NStr::CStr m_Body;
			NContainer::TCVector<CPullRequestReviewComment> m_Comments;
		};

		struct CPullRequestReview
		{
			uint64 m_ID = 0;
			NStr::CStr m_NodeID;
			NStr::CStr m_User;
			NStr::CStr m_AuthorAssociation;
			NStr::CStr m_State; // APPROVED, CHANGES_REQUESTED, COMMENTED, DISMISSED or PENDING
			NStr::CStr m_Body;
			NStr::CStr m_CommitID;
			NStr::CStr m_HtmlUrl;
			NTime::CTime m_SubmittedAt;
		};

		struct CPullRequestReviewThreadComment
		{
			uint64 m_ID = 0;
			NStr::CStr m_Author;         // The login; a GitHub App's without its "[bot]" suffix
			bool m_bAuthorIsBot = false; // The author is a GitHub App, never a user account that shares its login
			NStr::CStr m_Body;
		};

		/// Who wrote and who last edited an issue comment, a review or a review comment. GitHub lets people with write access edit others'.
		struct CCommentEdits
		{
			NStr::CStr m_Author;         // Login; empty for a deleted account
			NStr::CStr m_Editor;         // Login of the last editor; empty when it was never edited
			NTime::CTime m_LastEditedAt; // Invalid when it was never edited
		};

		/// A thread of inline review comments
		struct CPullRequestReviewThread
		{
			NStr::CStr m_ID;                                                  // GraphQL node id, which resolving takes
			bool m_bResolved = false;
			NStr::CStr m_Path;
			uint32 m_Line = 0;
			uint64 m_FirstCommentID = 0;
			NStr::CStr m_FirstCommentAuthor;                                  // The login; a GitHub App's without its "[bot]" suffix
			bool m_bFirstCommentAuthorIsBot = false;
			NStr::CStr m_FirstCommentBody;
			NContainer::TCVector<CPullRequestReviewThreadComment> m_Comments; // In order, the first 100
		};

		struct CPullRequestFile
		{
			NStr::CStr m_FileName;
			NStr::CStr m_PreviousFileName; // Set for renames
			NStr::CStr m_Status;           // added, removed, modified, renamed, copied, changed or unchanged
			NStr::CStr m_Sha;
			NStr::CStr m_Patch;            // Empty for binary files and patches GitHub considers too large
			uint32 m_nAdditions = 0;
			uint32 m_nDeletions = 0;
		};

		struct CCommitStatus
		{
			NStr::CStr m_State; // error, failure, pending or success
			NStr::CStr m_Context;
			NStr::CStr m_Description;
			NStr::CStr m_TargetUrl;
			NStr::CStr m_Creator;
			NTime::CTime m_CreatedAt;
			NTime::CTime m_UpdatedAt;
		};

		struct CCombinedStatus
		{
			NStr::CStr m_State;                             // failure, pending or success over every context
			NStr::CStr m_Sha;
			NContainer::TCVector<CCommitStatus> m_Statuses; // The latest status of each context
		};

		struct CCheckRun
		{
			uint64 m_ID = 0;
			NStr::CStr m_Name;
			NStr::CStr m_HeadSha;
			NStr::CStr m_Status;     // queued, in_progress or completed
			NStr::CStr m_Conclusion; // Empty until completed
			NStr::CStr m_HtmlUrl;
			NStr::CStr m_DetailsUrl;
			NStr::CStr m_AppSlug;
			NTime::CTime m_StartedAt;
			NTime::CTime m_CompletedAt;
		};

		/// Who may push to a protected branch and what GitHub requires of pushes to it, from its branch protection and the rulesets
		/// that apply to it
		struct CBranchRequirements
		{
			bool m_bProtected = false;
			bool m_bPushRestricted = false;               // Only m_PushUsers, m_PushTeams and m_PushApps may push
			NContainer::TCVector<NStr::CStr> m_PushUsers;
			NContainer::TCVector<NStr::CStr> m_PushTeams; // Team slugs
			NContainer::TCVector<NStr::CStr> m_PushApps;  // App slugs
			bool m_bRequiresLinearHistory = false;
			bool m_bAllowsForcePushes = false;
			bool m_bUpdatesRestrictedByRuleset = false;   // Only the bypass actors of a ruleset may push, and they aren't listed here
		};

		struct CInstallationRepository
		{
			NStr::CStr m_Owner;
			NStr::CStr m_Name;
			NStr::CStr m_CloneUrl; // This field holds the returned clone URL and is empty if the response has no string clone URL.
			NStr::CStr m_WebUrl;
		};

		CGitHostingProvider();

		virtual NConcurrency::TCFuture<void> f_Login(NEncoding::CEJsonSorted _LoginDetails) = 0;

		// The token the provider authenticates with, renewed first when it is about to expire. Lets tools outside the provider,
		// such as git and command line clients, act as the same identity.
		virtual NConcurrency::TCFuture<CAccessToken> f_GetAccessToken() = 0;

		// Every provider implements every operation, as for the ones before, and fails an operation it doesn't support with an error.
		virtual NConcurrency::TCFuture<CAccessToken> f_CreateAccessToken(CCreateAccessToken _Request) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCVector<CInstallationRepository>> f_ListInstallationRepositories() = 0;

		virtual NConcurrency::TCFuture<CGetRepository> f_CreateRepository(CCreateRepository _CreateRepository) = 0;
		virtual NConcurrency::TCFuture<CGetRepository> f_ForkRepository(NStr::CStr _Repository, CForkRepository _ForkRepository) = 0;
		virtual NConcurrency::TCFuture<CGetRepository> f_UpdateRepository(NStr::CStr _Repository, CRepository _RepositorySettings) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CGetRepository>> f_GetRepositories(NContainer::TCVector<NStr::CStr> _Organizations, bool _bPersonal) = 0;
		virtual NConcurrency::TCFuture<CGetRepository> f_GetRepository(NStr::CStr _Repository) = 0;

		// Returns true if the named owner (user / org name) is an organization on the provider,
		// false if it's a personal user account. Used to decide whether to pass `organization`
		// when forking — GitHub's fork API rejects `organization=<username>` with 422.
		virtual NConcurrency::TCFuture<bool> f_IsOrganization(NStr::CStr _Owner) = 0;

		// Returns the currently-authenticated user's identity (login, id, name) as known to
		// the provider. Used when deciding fork destination: personal forks can only be made
		// into the authenticated user's own namespace, while org forks require an organization
		// target. Must be called after a successful f_Login.
		virtual NConcurrency::TCFuture<CUser> f_GetAuthenticatedUser() = 0;

		virtual NConcurrency::TCFuture<void> f_RenameBranch(NStr::CStr _Repository, NStr::CStr _OldName, NStr::CStr _NewName) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCMap<NStr::CStr, CBranchProtectionRule>> f_GetBranchProtectionRules(NStr::CStr _Repository) = 0;
		virtual NConcurrency::TCFuture<void> f_UpdateBranchProtectionRule(NStr::CStr _Repository, NStr::CStr _RuleID, CBranchProtectionRule _Rule) = 0;
		virtual NConcurrency::TCFuture<NStr::CStr> f_CreateBranchProtectionRule(NStr::CStr _Repository, CBranchProtectionRule _Rule) = 0;
		virtual NConcurrency::TCFuture<void> f_DeleteBranchProtectionRule(NStr::CStr _Repository, NStr::CStr _RuleID) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCMap<NStr::CStr, NStr::CStr>> f_GetBranchProtectionRulePatterns(NStr::CStr _Repository);
		virtual NConcurrency::TCFuture<void> f_ResolveBranchProtectionRuleIDs(NStr::CStr _Repository, NStorage::TCOptional<NStr::CStr> _RuleID, CBranchProtectionRule _Rule);

		virtual NConcurrency::TCFuture<CRepositoryPermissions> f_GetRepositoryPermissions(NStr::CStr _Repository) = 0;
		virtual NConcurrency::TCFuture<NStr::CStr> f_GetCollaboratorPermission(NStr::CStr _Repository, NStr::CStr _User) = 0;
		virtual NConcurrency::TCFuture<void> f_AddRepositoryPermissions(NStr::CStr _Repository, CRepositoryPermissions _Permissions) = 0;
		virtual NConcurrency::TCFuture<void> f_RemoveRepositoryPermissions(NStr::CStr _Repository, NContainer::TCSet<NStr::CStr> _Teams, NContainer::TCSet<NStr::CStr> _Users) = 0;

		virtual NConcurrency::TCFuture<CRelease> f_CreateRelease(NStr::CStr _Repository, CCreateRelease _CreateRelease) = 0;
		virtual NConcurrency::TCFuture<NStorage::TCOptional<CRelease>> f_GetRelease(NStr::CStr _Repository, NStr::CStr _ReleaseTag) = 0;
		virtual NConcurrency::TCFuture<void> f_DeleteRelease(NStr::CStr _Repository, NStr::CStr _ReleaseID) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CRelease>> f_GetReleases(NStr::CStr _Repository) = 0;

		virtual NConcurrency::TCFuture<CReleaseAsset> f_UploadReleaseAsset(NStr::CStr _Repository, NStr::CStr _ReleaseIdentifier, CUploadReleaseAsset _UploadRelease) = 0;
		virtual NConcurrency::TCFuture<void> f_DownloadReleaseAsset(NStr::CStr _Repository, CDownloadReleaseAsset _DownloadRelease) = 0;
		virtual NConcurrency::TCFuture<void> f_DownloadPublicReleaseAsset(NStr::CStr _Repository, CDownloadPublicReleaseAsset _DownloadRelease) = 0;
		virtual NConcurrency::TCFuture<void> f_DeleteReleaseAsset(NStr::CStr _Repository, NStr::CStr _Identifier) = 0;
		virtual NConcurrency::TCFuture<NStr::CStr> f_GetPublicReleaseAssetUrl(NStr::CStr _Repository, NStr::CStr _TagName, NStr::CStr _AssetName) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCMap<NStr::CStr, CGenericRuleset>> f_GetGenericRulesets(NStr::CStr _Repository) = 0;
		virtual NConcurrency::TCFuture<CGenericRuleset> f_PopulateGenericRulesetIDs(NStr::CStr _Repository, CGenericRuleset _Ruleset) = 0;
		virtual NConcurrency::TCFuture<void> f_UpdateGenericRuleset(NStr::CStr _Repository, NStr::CStr _ID, CGenericRuleset _Ruleset) = 0;
		virtual NConcurrency::TCFuture<NStr::CStr> f_CreateGenericRuleset(NStr::CStr _Repository, CGenericRuleset _Ruleset) = 0;
		virtual NConcurrency::TCFuture<void> f_DeleteGenericRuleset(NStr::CStr _Repository, NStr::CStr _ID) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCMap<NStr::CStr, NStr::CStr>> f_GetGenericRulesetNames(NStr::CStr _Repository);

		virtual NConcurrency::TCFuture<CActionsSettings> f_GetActionsSettings(NStr::CStr _Repository) = 0;
		virtual NConcurrency::TCFuture<void> f_UpdateActionsSettings(NStr::CStr _Repository, CActionsSettings _ActionsSettings) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCVector<CWorkflowRun>> f_GetWorkflowRuns(NStr::CStr _Repository, NStr::CStr _Workflow, CWorkflowRunFilter _Filter) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CWorkflowJob>> f_GetWorkflowRunJobs(NStr::CStr _Repository, uint64 _RunID, bool _bAllAttempts) = 0;
		virtual NConcurrency::TCFuture<NStr::CStr> f_GetWorkflowJobLog(NStr::CStr _Repository, uint64 _JobID, umint _MaxSize) = 0;
		virtual NConcurrency::TCFuture<NContainer::CByteVector> f_GetFileContents(NStr::CStr _Repository, NStr::CStr _Path, NStr::CStr _Ref) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCVector<CPullRequest>> f_GetPullRequests(NStr::CStr _Repository, CPullRequestFilter _Filter) = 0;
		virtual NConcurrency::TCFuture<CPullRequest> f_GetPullRequest(NStr::CStr _Repository, uint64 _Number) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CPullRequestFeedback>> f_GetPullRequestFeedback(NStr::CStr _Repository, uint64 _Number, NTime::CTime _Since) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CPullRequestReview>> f_GetPullRequestReviews(NStr::CStr _Repository, uint64 _Number) = 0;
		virtual NConcurrency::TCFuture<CPullRequestReview> f_CreatePullRequestReview(NStr::CStr _Repository, uint64 _Number, CCreatePullRequestReview _Review) = 0;
		virtual NConcurrency::TCFuture<void> f_DismissPullRequestReview(NStr::CStr _Repository, uint64 _Number, uint64 _ReviewID, NStr::CStr _Message) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CPullRequestReviewThread>> f_GetPullRequestReviewThreads(NStr::CStr _Repository, uint64 _Number) = 0;
		virtual NConcurrency::TCFuture<void> f_ResolveReviewThread(NStr::CStr _ThreadID) = 0;
		virtual NConcurrency::TCFuture<CCommentEdits> f_GetCommentEdits(NStr::CStr _NodeID) = 0;
		virtual NConcurrency::TCFuture<uint64> f_ReplyToReviewComment(NStr::CStr _Repository, uint64 _Number, uint64 _CommentID, NStr::CStr _Body) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CPullRequestFile>> f_GetPullRequestFiles(NStr::CStr _Repository, uint64 _Number) = 0;

		virtual NConcurrency::TCFuture<NContainer::TCVector<CIssueSearchResult>> f_SearchIssues(CIssueSearchFilter _Filter) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CIssueComment>> f_GetIssueComments(NStr::CStr _Repository, uint64 _Number, NTime::CTime _Since) = 0;
		virtual NConcurrency::TCFuture<CIssueComment> f_CreateIssueComment(NStr::CStr _Repository, uint64 _Number, NStr::CStr _Body) = 0;
		virtual NConcurrency::TCFuture<CIssueComment> f_UpdateIssueComment(NStr::CStr _Repository, uint64 _CommentID, NStr::CStr _Body) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CIssueEvent>> f_GetIssueEvents(NStr::CStr _Repository, uint64 _Number) = 0;
		virtual NConcurrency::TCFuture<void> f_CreateReaction(NStr::CStr _Repository, EReactionSubject _Subject, uint64 _ID, NStr::CStr _Content) = 0;

		virtual NConcurrency::TCFuture<ETeamMembershipState> f_GetTeamMembership(NStr::CStr _Organization, NStr::CStr _TeamSlug, NStr::CStr _User) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CApiRateLimitStatus>> f_GetApiRateLimits() = 0;
		virtual NConcurrency::TCFuture<CBranchRequirements> f_GetBranchRequirements(NStr::CStr _Repository, NStr::CStr _Branch) = 0;

		virtual NConcurrency::TCFuture<void> f_SetCommitStatus(NStr::CStr _Repository, NStr::CStr _Sha, CCommitStatus _Status) = 0;
		virtual NConcurrency::TCFuture<CCombinedStatus> f_GetCombinedStatus(NStr::CStr _Repository, NStr::CStr _Ref) = 0;
		virtual NConcurrency::TCFuture<NContainer::TCVector<CCheckRun>> f_GetCheckRuns(NStr::CStr _Repository, NStr::CStr _Ref) = 0;

		// Only for a GitHub App login: a new installation token limited to _Request, which the provider doesn't use itself
		virtual NConcurrency::TCFuture<CAccessToken> f_CreateRestrictedAccessToken(CRestrictedAccessTokenRequest _Request) = 0;

		static NContainer::TCMap<NStr::CStr, NStr::CStr> fs_EnumHostingProviders();
		static NConcurrency::TCActor<CGitHostingProvider> fs_CreateHostingProvider(NStr::CStr const &_ClassName);
	};
}

#define	DMibGitHostingProviderRegister(d_ClassName) \
	struct CGitHostingProviderFactory_##d_ClassName : public NMib::NGit::ICGitHostingProviderFactory \
	{ \
		NConcurrency::TCActor<CGitHostingProvider> operator () () override; \
	}; \
	DMibRuntimeClassNamedCasted \
		( \
			NMib::NGit::ICGitHostingProviderFactory \
			, CGitHostingProviderFactory_##d_ClassName \
			, CGitHostingProviderFactory_##d_ClassName \
			, NMib::NGit::ICGitHostingProviderFactory \
		) \
	NConcurrency::TCActor<CGitHostingProvider> CGitHostingProviderFactory_##d_ClassName::operator ()() \
	{ \
		return fg_Construct<d_ClassName>(); \
	} \
	void fg_Malterlib_MakeActive_##d_ClassName() \
	{ \
		DMibRuntimeClassMakeActive(CGitHostingProviderFactory_##d_ClassName); \
	}

#define	DMibGitHostingProviderMakeActiveDefine(d_ClassName) extern void fg_Malterlib_MakeActive_##d_ClassName()
#define	DMibGitHostingProviderMakeActive(d_ClassName) fg_Malterlib_MakeActive_##d_ClassName()

#ifndef DMibPNoShortCuts
using namespace NMib::NGit;
#endif

#include "Malterlib_Git_HostingProvider.hpp"
