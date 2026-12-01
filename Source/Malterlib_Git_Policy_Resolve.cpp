// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_Policy.h"

#include <Mib/Function/Function>

namespace NMib::NGit
{
	namespace
	{
		struct CLocation
		{
			CLocation f_Member(CStr const &_Name) const;
			CLocation f_Element(umint _iElement) const;
			CStr f_Describe() const;

			CStr m_Where;
			CStr m_Path;
		};

		using FValidate = TCFunction<void (CEJsonSorted const &_Value, CLocation const &_Location)>;

		struct CField
		{
			FValidate m_fValidate;
			bool m_bRequired = false;
		};

		using CFields = TCMap<CStr, CField>;

		enum class EEntryNull : uint32
		{
			mc_Invalid
			, mc_RemovesEntry // A null entry removes what an earlier layer of the merge set for it
		};

		CLocation CLocation::f_Member(CStr const &_Name) const
		{
			if (m_Path.f_IsEmpty())
				return {.m_Where = m_Where, .m_Path = _Name};

			return {.m_Where = m_Where, .m_Path = "{}.{}"_f << m_Path << _Name};
		}

		CLocation CLocation::f_Element(umint _iElement) const
		{
			return {.m_Where = m_Where, .m_Path = "{}[{}]"_f << m_Path << _iElement};
		}

		CStr CLocation::f_Describe() const
		{
			if (m_Path.f_IsEmpty())
				return m_Where;

			return "'{}' of {}"_f << m_Path << m_Where;
		}

		CField fg_Optional(FValidate &&_fValidate)
		{
			return {.m_fValidate = fg_Move(_fValidate)};
		}

		CField fg_Required(FValidate &&_fValidate)
		{
			return {.m_fValidate = fg_Move(_fValidate), .m_bRequired = true};
		}

		FValidate fg_Bool()
		{
			return [](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsBoolean())
						DMibError("{} must be true or false"_f << _Location.f_Describe());
				}
			;
		}

		// _Max is the largest value of the type that the parsed policy stores the integer in
		FValidate fg_Count(int64 _Max)
		{
			return [_Max](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsInteger() || _Value.f_Integer() < 0 || _Value.f_Integer() > _Max)
						DMibError("{} must be an integer from 0 to {}"_f << _Location.f_Describe() << _Max);
				}
			;
		}

		FValidate fg_String()
		{
			return [](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsString())
						DMibError("{} must be a string"_f << _Location.f_Describe());
				}
			;
		}

		FValidate fg_StringOrNull()
		{
			return [](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsString() && !_Value.f_IsNull())
						DMibError("{} must be a string or null"_f << _Location.f_Describe());
				}
			;
		}

		FValidate fg_Enum(TCVector<CStr> &&_Values)
		{
			return [Values = fg_Move(_Values)](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsString() || Values.f_Contains(_Value.f_String()) < 0)
						DMibError("{} must be one of: {}"_f << _Location.f_Describe() << CStr::fs_Join(Values, ", "));
				}
			;
		}

		FValidate fg_ArrayOf(FValidate &&_fElement)
		{
			return [fElement = fg_Move(_fElement)](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsArray())
						DMibError("{} must be an array"_f << _Location.f_Describe());

					umint iElement = 0;
					for (auto &Element : _Value.f_Array())
						fElement(Element, _Location.f_Element(iElement++));
				}
			;
		}

		FValidate fg_MapOf(FValidate &&_fValue, EEntryNull _Null)
		{
			return [fValue = fg_Move(_fValue), _Null](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsObject())
						DMibError("{} must be an object"_f << _Location.f_Describe());

					for (auto &Member : _Value.f_Object())
					{
						if (_Null == EEntryNull::mc_RemovesEntry && Member.f_Value().f_IsNull())
							continue;

						fValue(Member.f_Value(), _Location.f_Member(Member.f_Name()));
					}
				}
			;
		}

		/// A map whose names are what the policy applies, as ruleset names and branch patterns, which can't be empty.
		FValidate fg_NamedEntries(FValidate &&_fMap)
		{
			return [fMap = fg_Move(_fMap)](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					fMap(_Value, _Location);

					for (auto &Member : _Value.f_Object())
					{
						if (Member.f_Name().f_IsEmpty())
							DMibError("{} has an entry with an empty name"_f << _Location.f_Describe());
					}
				}
			;
		}

		void fg_ValidateMembers(CEJsonSorted const &_Value, CLocation const &_Location, CFields const &_Fields, EEntryNull _Null)
		{
			if (!_Value.f_IsObject())
				DMibError("{} must be an object"_f << _Location.f_Describe());

			for (auto &Member : _Value.f_Object())
			{
				auto &Name = Member.f_Name();

				auto *pField = _Fields.f_FindEqual(Name);
				if (!pField)
					DMibError("Unrecognized key '{}' in {}"_f << Name << _Location.f_Describe());

				if (_Null == EEntryNull::mc_RemovesEntry && Member.f_Value().f_IsNull())
					continue;

				pField->m_fValidate(Member.f_Value(), _Location.f_Member(Name));
			}

			for (auto &Field : _Fields.f_Entries())
			{
				if (Field.f_Value().m_bRequired && !_Value.f_GetMember(Field.f_Key()))
					DMibError("{} has no '{}'"_f << _Location.f_Describe() << Field.f_Key());
			}
		}

		FValidate fg_Object(CFields &&_Fields, EEntryNull _Null = EEntryNull::mc_Invalid)
		{
			return [Fields = fg_Move(_Fields), _Null](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					fg_ValidateMembers(_Value, _Location, Fields, _Null);
				}
			;
		}

		/// An object whose Type member selects which other members it has.
		FValidate fg_TypedObject(TCMap<CStr, CFields> &&_Types)
		{
			for (auto &Fields : _Types)
				Fields["Type"] = fg_Required(fg_String());

			return [Types = fg_Move(_Types)](CEJsonSorted const &_Value, CLocation const &_Location)
				{
					if (!_Value.f_IsObject())
						DMibError("{} must be an object"_f << _Location.f_Describe());

					auto *pType = _Value.f_GetMember("Type");
					if (!pType || !pType->f_IsString())
						DMibError("{} has no Type"_f << _Location.f_Describe());

					auto *pFields = Types.f_FindEqual(pType->f_String());
					if (!pFields)
						DMibError("Unknown Type '{}' in {}"_f << pType->f_String() << _Location.f_Describe());

					fg_ValidateMembers(_Value, _Location, *pFields, EEntryNull::mc_Invalid);
				}
			;
		}

		CFields fg_NamedActorFields()
		{
			return {{"Value", fg_Required(fg_String())}};
		}

		FValidate fg_BranchProtectionActor()
		{
			return fg_TypedObject({{"User", fg_NamedActorFields()}, {"Team", fg_NamedActorFields()}, {"App", fg_NamedActorFields()}});
		}

		FValidate fg_GenericRuleActor()
		{
			return fg_TypedObject
				(
					{
						{"User", fg_NamedActorFields()}
						, {"Team", fg_NamedActorFields()}
						, {"App", fg_NamedActorFields()}
						, {"RepositoryRole", fg_NamedActorFields()}
						, {"OrganizationAdmin", {}}
						, {"DeployKey", {}}
					}
				)
			;
		}

		FValidate fg_RequiredStatusCheck()
		{
			return fg_Object({{"Context", fg_Required(fg_String())}, {"App", fg_Optional(fg_String())}});
		}

		FValidate fg_BranchProtectionRule()
		{
			return fg_Object
				(
					{
						{"Creator", fg_Optional(fg_String())}
						, {"PushAllowances", fg_Optional(fg_ArrayOf(fg_BranchProtectionActor()))}
						, {"ReviewDismissalAllowances", fg_Optional(fg_ArrayOf(fg_BranchProtectionActor()))}
						, {"BypassForcePushAllowances", fg_Optional(fg_ArrayOf(fg_BranchProtectionActor()))}
						, {"BypassPullRequestAllowances", fg_Optional(fg_ArrayOf(fg_BranchProtectionActor()))}
						, {"RequiredStatusCheckContexts", fg_Optional(fg_ArrayOf(fg_String()))}
						, {"RequiredStatusChecks", fg_Optional(fg_ArrayOf(fg_RequiredStatusCheck()))}
						, {"RequiredApprovingReviewCount", fg_Optional(fg_Count(TCLimitsInt<uint32>::mc_Max))}
						, {"AllowsForcePushes", fg_Optional(fg_Bool())}
						, {"AllowsDeletions", fg_Optional(fg_Bool())}
						, {"BlocksCreations", fg_Optional(fg_Bool())}
						, {"DismissesStaleReviews", fg_Optional(fg_Bool())}
						, {"IsAdminEnforced", fg_Optional(fg_Bool())}
						, {"RequiresApprovingReviews", fg_Optional(fg_Bool())}
						, {"RequiresCodeOwnerReviews", fg_Optional(fg_Bool())}
						, {"RequiresCommitSignatures", fg_Optional(fg_Bool())}
						, {"RequiresConversationResolution", fg_Optional(fg_Bool())}
						, {"RequiresLinearHistory", fg_Optional(fg_Bool())}
						, {"RequiresStatusChecks", fg_Optional(fg_Bool())}
						, {"RequiresStrictStatusChecks", fg_Optional(fg_Bool())}
						, {"RestrictsPushes", fg_Optional(fg_Bool())}
						, {"RestrictsReviewDismissals", fg_Optional(fg_Bool())}
					}
				)
			;
		}

		CFields fg_StringMatchFields()
		{
			return
				{
					{"Pattern", fg_Required(fg_String())}
					, {"Operator", fg_Optional(fg_Enum({"StartsWith", "EndsWith", "Contains", "Regex"}))}
					, {"Name", fg_Optional(fg_String())}
					, {"Negate", fg_Optional(fg_Bool())}
				}
			;
		}

		FValidate fg_GenericRule()
		{
			CFields PullRequestFields =
				{
					{"RequiredApprovingReviewCount", fg_Optional(fg_Count(TCLimitsInt<uint8>::mc_Max))}
					, {"DismissStaleReviewsOnPush", fg_Optional(fg_Bool())}
					, {"RequireCodeOwnerReview", fg_Optional(fg_Bool())}
					, {"RequireLastPushApproval", fg_Optional(fg_Bool())}
					, {"RequireReviewThreadResolution", fg_Optional(fg_Bool())}
					, {"AllowedMergeMethods", fg_Optional(fg_ArrayOf(fg_Enum({"Merge", "Squash", "Rebase"})))}
				}
			;

			CFields StatusChecksFields =
				{
					{"RequiredStatusChecks", fg_Optional(fg_ArrayOf(fg_RequiredStatusCheck()))}
					, {"PullRequestsMustBeTestedWithLatestCode", fg_Optional(fg_Bool())}
				}
			;

			FValidate fRequiredWorkflow = fg_Object
				(
					{
						{"Path", fg_Required(fg_String())}
						, {"WorkflowRepository", fg_Required(fg_String())}
						, {"Ref", fg_Optional(fg_String())}
						, {"Sha", fg_Optional(fg_String())}
					}
				)
			;

			return fg_TypedObject
				(
					{
						{"Creation", {}}
						, {"Update", {{"AllowFetchAndMerge", fg_Optional(fg_Bool())}}}
						, {"Deletion", {}}
						, {"LinearHistory", {}}
						, {"Deployments", {{"RequiredDeploymentEnvironments", fg_Optional(fg_ArrayOf(fg_String()))}}}
						, {"Signatures", {}}
						, {"PullRequest", fg_Move(PullRequestFields)}
						, {"StatusChecks", fg_Move(StatusChecksFields)}
						, {"FastForwardOnly", {}}
						, {"CommitMessage", fg_StringMatchFields()}
						, {"CommitAuthorEmail", fg_StringMatchFields()}
						, {"CommitterEmail", fg_StringMatchFields()}
						, {"BranchName", fg_StringMatchFields()}
						, {"TagName", fg_StringMatchFields()}
						, {"Workflow", {{"Workflows", fg_Required(fg_ArrayOf(fg_Move(fRequiredWorkflow)))}}}
					}
				)
			;
		}

		FValidate fg_GenericRuleset()
		{
			FValidate fBypassActor = fg_Object
				(
					{
						{"Actor", fg_Required(fg_GenericRuleActor())}
						, {"Mode", fg_Optional(fg_Enum({"Always", "PullRequest"}))}
					}
				)
			;

			return fg_Object
				(
					{
						{"Target", fg_Optional(fg_Enum({"Branch", "Tag"}))}
						, {"IncludeRefNames", fg_Optional(fg_ArrayOf(fg_String()))}
						, {"ExcludeRefNames", fg_Optional(fg_ArrayOf(fg_String()))}
						, {"BypassActors", fg_Optional(fg_ArrayOf(fg_Move(fBypassActor)))}
						, {"Rules", fg_Optional(fg_ArrayOf(fg_GenericRule()))}
						, {"Enforcement", fg_Optional(fg_Enum({"Disabled", "Active", "Evaluate"}))}
					}
				)
			;
		}

		FValidate fg_RepositorySettings()
		{
			return fg_Object
				(
					{
						{"Name", fg_Optional(fg_String())}
						, {"Description", fg_Optional(fg_String())}
						, {"Homepage", fg_Optional(fg_String())}
						, {"DefaultBranch", fg_Optional(fg_String())}
						, {"IsPrivate", fg_Optional(fg_Bool())}
						, {"IsTemplate", fg_Optional(fg_Bool())}
						, {"HasIssues", fg_Optional(fg_Bool())}
						, {"HasProjects", fg_Optional(fg_Bool())}
						, {"HasWiki", fg_Optional(fg_Bool())}
						, {"HasDiscussions", fg_Optional(fg_Bool())}
						, {"HasDownloads", fg_Optional(fg_Bool())}
						, {"AllowForking", fg_Optional(fg_Bool())}
						, {"AllowSquashMerge", fg_Optional(fg_Bool())}
						, {"AllowMergeCommit", fg_Optional(fg_Bool())}
						, {"AllowRebaseMerge", fg_Optional(fg_Bool())}
						, {"AllowAutoMerge", fg_Optional(fg_Bool())}
						, {"AllowUpdateBranch", fg_Optional(fg_Bool())}
						, {"WebCommitSignoffRequired", fg_Optional(fg_Bool())}
						, {"DeleteBranchOnMerge", fg_Optional(fg_Bool())}
						, {"UseSquashPrTitleAsDefault", fg_Optional(fg_Bool())}
						, {"Archived", fg_Optional(fg_Bool())}
						, {"SquashMergeCommitTitle", fg_Optional(fg_Enum({"PrTitle", "CommitOrPrTitle"}))}
						, {"SquashMergeCommitMessage", fg_Optional(fg_Enum({"PrBody", "CommitMessages", "Blank"}))}
						, {"MergeCommitTitle", fg_Optional(fg_Enum({"PrTitle", "MergeMessage"}))}
						, {"MergeCommitMessage", fg_Optional(fg_Enum({"PrBody", "PrTitle", "Blank"}))}
						, {"Security_AdvancedEnable", fg_Optional(fg_Bool())}
						, {"Security_SecretScanning", fg_Optional(fg_Bool())}
						, {"Security_SecretScanningPushProtection", fg_Optional(fg_Bool())}
						, {"CustomProperties", fg_Optional(fg_MapOf(fg_StringOrNull(), EEntryNull::mc_Invalid))}
					}
					, EEntryNull::mc_RemovesEntry
				)
			;
		}

		FValidate fg_Permissions()
		{
			return fg_Object
				(
					{
						{"RemoveOther", fg_Optional(fg_Bool())}
						, {"Teams", fg_Optional(fg_MapOf(fg_String(), EEntryNull::mc_RemovesEntry))}
						, {"Users", fg_Optional(fg_MapOf(fg_String(), EEntryNull::mc_RemovesEntry))}
					}
					, EEntryNull::mc_RemovesEntry
				)
			;
		}

		FValidate fg_ActionsSettings()
		{
			FValidate fAllowedActions = fg_TypedObject
				(
					{
						{"All", {}}
						, {"LocalOnly", {}}
						,
						{
							"Selected"
							,
							{
								{"GithubOwnedAllowed", fg_Optional(fg_Bool())}
								, {"VerifiedAllowed", fg_Optional(fg_Bool())}
								, {"PatternsAllowed", fg_Optional(fg_ArrayOf(fg_String()))}
							}
						}
					}
				)
			;

			return fg_Object
				(
					{
						{"ActionsEnabled", fg_Optional(fg_Bool())}
						, {"AllowedActions", fg_Optional(fg_Move(fAllowedActions))}
						, {"AccessOutsideOfRepository", fg_Optional(fg_Enum({"None", "User", "Organization"}))}
						, {"DefaultPermissions", fg_Optional(fg_Enum({"Read", "Write"}))}
						, {"CanApprovePullRequestReviews", fg_Optional(fg_Bool())}
					}
					, EEntryNull::mc_RemovesEntry
				)
			;
		}

		/// Validates a policy or policy fragment as written, before it is merged: a null entry where layers merge is valid there.
		FValidate fg_PolicyPart()
		{
			return fg_Object
				(
					{
						{"Fragments", fg_Optional(fg_ArrayOf(fg_String()))}
						, {"RepositorySettings", fg_Optional(fg_RepositorySettings())}
						, {"Permissions", fg_Optional(fg_Permissions())}
						, {"BranchProtection", fg_Optional(fg_NamedEntries(fg_MapOf(fg_BranchProtectionRule(), EEntryNull::mc_RemovesEntry)))}
						, {"GenericRules", fg_Optional(fg_NamedEntries(fg_MapOf(fg_GenericRuleset(), EEntryNull::mc_RemovesEntry)))}
						, {"ActionsSettings", fg_Optional(fg_ActionsSettings())}
						, {"RemoveOther", fg_Optional(fg_Object({{"BranchProtection", fg_Optional(fg_Bool())}, {"GenericRules", fg_Optional(fg_Bool())}}, EEntryNull::mc_RemovesEntry))}
					}
				)
			;
		}

		bool fg_IsPermissionsMap(CStr const &_Section, CStr const &_Field)
		{
			return _Section == "Permissions" && (_Field == "Teams" || _Field == "Users");
		}

		void fg_MergeEntries(CEJsonSorted &o_Destination, CEJsonSorted const &_Source)
		{
			if (!o_Destination.f_IsObject())
				o_Destination = CEJsonSorted(EJsonType_Object);

			for (auto &Member : _Source.f_Object())
				o_Destination[Member.f_Name()] = Member.f_Value();
		}

		/// Sections merge by their entries, which a later layer replaces whole, except the Teams and Users of Permissions, which merge by their entries too.
		void fg_MergeSections(CEJsonSorted &o_Resolved, CEJsonSorted const &_Part)
		{
			for (auto &Section : _Part.f_Object())
			{
				auto &SectionName = Section.f_Name();
				if (SectionName == "Fragments")
					continue;

				auto &Destination = o_Resolved[SectionName];
				if (!Destination.f_IsObject())
					Destination = CEJsonSorted(EJsonType_Object);

				for (auto &Entry : Section.f_Value().f_Object())
				{
					auto &DestinationEntry = Destination[Entry.f_Name()];

					if (fg_IsPermissionsMap(SectionName, Entry.f_Name()) && Entry.f_Value().f_IsObject())
						fg_MergeEntries(DestinationEntry, Entry.f_Value());
					else
						DestinationEntry = Entry.f_Value();
				}
			}
		}

		void fg_RemoveNullEntries(CEJsonSorted &o_Object)
		{
			TCVector<CStr> NullEntries;
			for (auto &Member : o_Object.f_Object())
			{
				if (Member.f_Value().f_IsNull())
					NullEntries.f_Insert(Member.f_Name());
			}

			for (auto &Name : NullEntries)
				o_Object.f_RemoveMember(Name);
		}

		void fg_MergeFragments(CEJsonSorted &o_Resolved, CEJsonSorted const &_Part, CEJsonSorted const &_Fragments, FValidate const &_fValidate, TCVector<CStr> &o_Including);

		void fg_MergeFragment(CEJsonSorted &o_Resolved, CStr const &_Name, CEJsonSorted const &_Fragments, FValidate const &_fValidate, TCVector<CStr> &o_Including)
		{
			if (o_Including.f_Contains(_Name) >= 0)
				DMibError("Policy fragment '{}' includes itself: {} -> {}"_f << _Name << CStr::fs_Join(o_Including, " -> ") << _Name);

			auto *pFragment = _Fragments.f_IsObject() ? _Fragments.f_GetMember(_Name) : nullptr;
			if (!pFragment)
				DMibError("Unknown policy fragment '{}'"_f << _Name);

			_fValidate(*pFragment, {.m_Where = "policy fragment '{}'"_f << _Name});

			o_Including.f_Insert(_Name);
			fg_MergeFragments(o_Resolved, *pFragment, _Fragments, _fValidate, o_Including);
			o_Including.f_SetLen(o_Including.f_GetLen() - 1);

			fg_MergeSections(o_Resolved, *pFragment);
		}

		void fg_MergeFragments(CEJsonSorted &o_Resolved, CEJsonSorted const &_Part, CEJsonSorted const &_Fragments, FValidate const &_fValidate, TCVector<CStr> &o_Including)
		{
			if (auto *pNames = _Part.f_GetMember("Fragments"))
			{
				for (auto &Name : pNames->f_Array())
					fg_MergeFragment(o_Resolved, Name.f_String(), _Fragments, _fValidate, o_Including);
			}
		}

		void fg_ValidateFragmentsObject(CEJsonSorted const &_Fragments)
		{
			if (_Fragments.f_IsValid() && !_Fragments.f_IsObject())
				DMibError("The policy fragments must be an object of fragments by name");
		}
	}

	/// Merges the fragments that _Policy lists in Fragments, in order, and then the sections of _Policy itself, and returns the policy to apply.
	/// A fragment's own Fragments merge before its sections. Sections merge by entry: a ruleset, branch protection pattern, repository or
	/// actions setting, team or user permission or RemoveOther setting of a later layer replaces that of an earlier one, and a null entry
	/// removes it. Throws for an unknown fragment, a fragment that includes itself, or a key or value that a policy can't have.
	CEJsonSorted fg_ResolveRepositoryPolicy(CEJsonSorted const &_Fragments, CEJsonSorted const &_Policy)
	{
		fg_ValidateFragmentsObject(_Fragments);

		auto fValidate = fg_PolicyPart();
		fValidate(_Policy, {.m_Where = "the policy"});

		CEJsonSorted Resolved(EJsonType_Object);
		TCVector<CStr> Including;
		fg_MergeFragments(Resolved, _Policy, _Fragments, fValidate, Including);
		fg_MergeSections(Resolved, _Policy);

		for (auto &Section : Resolved.f_Object())
		{
			auto &SectionValue = Section.f_Value();
			fg_RemoveNullEntries(SectionValue);

			if (Section.f_Name() != "Permissions")
				continue;

			for (auto &Field : SectionValue.f_Object())
			{
				if (Field.f_Value().f_IsObject())
					fg_RemoveNullEntries(Field.f_Value());
			}
		}

		return Resolved;
	}

	/// Validates every fragment of _Fragments, also those no policy uses, and the fragments each includes. Throws as fg_ResolveRepositoryPolicy.
	void fg_ValidateRepositoryPolicyFragments(CEJsonSorted const &_Fragments)
	{
		fg_ValidateFragmentsObject(_Fragments);
		if (!_Fragments.f_IsValid())
			return;

		auto fValidate = fg_PolicyPart();

		for (auto &Fragment : _Fragments.f_Object())
		{
			CEJsonSorted Resolved(EJsonType_Object);
			TCVector<CStr> Including;
			fg_MergeFragment(Resolved, Fragment.f_Name(), _Fragments, fValidate, Including);
		}
	}
}
