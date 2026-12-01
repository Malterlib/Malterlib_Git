// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Platform>

#include <Mib/Encoding/JsonShortcuts>
#include <Mib/File/File>
#include <Mib/Git/HostingProvider>

#include "Malterlib_Git_App_GitPolicyManager.h"

namespace NMib::NGit::NGitPolicyManager
{
	namespace
	{
		struct CNameFilter
		{
			CNameFilter(CEJsonSorted const &_Filters, CStr const &_IncludeKey, CStr const &_ExcludeKey, CStr const &_IncludeWildcardsKey, CStr const &_ExcludeWildcardsKey);

			bool f_IsActive() const;
			bool f_Matches(CStr const &_Name) const;

			TCVector<CStr> m_Exclude;
			TCVector<CStr> m_Include;
			TCVector<CStr> m_ExcludeWildcards;
			TCVector<CStr> m_IncludeWildcards;
		};

		struct CPolicy
		{
			bool f_Matches(CGitHostingProvider::CRepository const &_Repository) const;

			CStr m_Name;
			CNameFilter m_RepositoryFilter;
			CNameFilter m_DefaultBranchFilter;
			TCOptional<bool> m_IsPrivate; // Matches only repositories of this visibility when set
			CEJsonSorted m_Policy;        // The sections of the policy merged with its fragments
		};

		struct CConfig
		{
			CStr m_Provider;
			CEJsonSorted m_Authentication;
			TCVector<CStr> m_Organizations;
			TCVector<CPolicy> m_Policies;
			TCActor<CGitHostingProvider> m_HostingProvider;
		};

		CNameFilter::CNameFilter(CEJsonSorted const &_Filters, CStr const &_IncludeKey, CStr const &_ExcludeKey, CStr const &_IncludeWildcardsKey, CStr const &_ExcludeWildcardsKey)
		{
			if (auto pValue = _Filters.f_GetMember(_ExcludeKey))
				m_Exclude = pValue->f_StringArray();

			if (auto pValue = _Filters.f_GetMember(_IncludeKey))
				m_Include = pValue->f_StringArray();

			if (auto pValue = _Filters.f_GetMember(_ExcludeWildcardsKey))
				m_ExcludeWildcards = pValue->f_StringArray();

			if (auto pValue = _Filters.f_GetMember(_IncludeWildcardsKey))
				m_IncludeWildcards = pValue->f_StringArray();
		}

		bool CNameFilter::f_IsActive() const
		{
			return !m_Include.f_IsEmpty() || !m_IncludeWildcards.f_IsEmpty();
		}

		bool CNameFilter::f_Matches(CStr const &_Name) const
		{
			if
			(
				f_IsActive()
				&& m_Include.f_Contains(_Name) < 0
				&& !NStr::fg_StrMatchesAnyWildcardInContainer<EMatchWildcardResult_WholeStringMatchedAndPatternExhausted>(_Name, m_IncludeWildcards)
			)
			{
				return false;
			}

			if (m_Exclude.f_Contains(_Name) >= 0 || NStr::fg_StrMatchesAnyWildcardInContainer<EMatchWildcardResult_WholeStringMatchedAndPatternExhausted>(_Name, m_ExcludeWildcards))
				return false;

			return true;
		}

		bool CPolicy::f_Matches(CGitHostingProvider::CRepository const &_Repository) const
		{
			if (!_Repository.m_Name)
				return false;

			if (m_IsPrivate && (!_Repository.m_IsPrivate || *_Repository.m_IsPrivate != *m_IsPrivate))
				return false;

			if (!m_RepositoryFilter.f_Matches(*_Repository.m_Name))
				return false;

			if (!_Repository.m_DefaultBranch)
				return !m_DefaultBranchFilter.f_IsActive();

			return m_DefaultBranchFilter.f_Matches(*_Repository.m_DefaultBranch);
		}

		bool fg_BoolSetting(CEJsonSortedYaml const &_Config, CStr const &_Name, bool _bDefault)
		{
			auto *pValue = _Config.f_GetMember(_Name);
			if (!pValue)
				return _bDefault;

			if (!pValue->f_IsBoolean())
				DMibError("{} must be true or false"_f << _Name);

			return pValue->f_Boolean();
		}

		void fg_CheckKeys(CEJsonSorted const &_Object, TCSet<CStr> const &_Keys, CStr const &_Where)
		{
			if (!_Object.f_IsObject())
				DMibError("{} must be an object"_f << _Where);

			for (auto &Member : _Object.f_Object())
			{
				if (!_Keys.f_FindEqual(Member.f_Name()))
					DMibError("Unrecognized key '{}' in {}"_f << Member.f_Name() << _Where);
			}
		}

		/// The keys of a policy that select its repositories. Its other keys are the policy itself.
		TCSet<CStr> fg_PolicyFilterKeys()
		{
			return
				{
					"Name"
					, "IncludeRepository"
					, "ExcludeRepository"
					, "IncludeRepositoryWildcards"
					, "ExcludeRepositoryWildcards"
					, "IncludeDefaultBranch"
					, "ExcludeDefaultBranch"
					, "IncludeDefaultBranchWildcards"
					, "ExcludeDefaultBranchWildcards"
					, "IncludeRepositoryType"
				}
			;
		}

		CPolicy fg_ParsePolicy(CEJsonSorted const &_PolicyJson, CEJsonSorted const &_Fragments)
		{
			if (!_PolicyJson.f_IsObject())
				DMibError("A policy must be an object");

			auto FilterKeys = fg_PolicyFilterKeys();

			CEJsonSorted Filters(EJsonType_Object);
			CEJsonSorted Sections(EJsonType_Object);
			for (auto &Member : _PolicyJson.f_Object())
			{
				if (FilterKeys.f_FindEqual(Member.f_Name()))
					Filters[Member.f_Name()] = Member.f_Value();
				else
					Sections[Member.f_Name()] = Member.f_Value();
			}

			auto *pName = Filters.f_GetMember("Name");
			if (!pName || !pName->f_IsString() || pName->f_String().f_IsEmpty())
				DMibError("A policy needs a Name");

			TCOptional<bool> IsPrivate;
			if (auto pValue = Filters.f_GetMember("IncludeRepositoryType"))
			{
				if (!pValue->f_IsString())
					DMibError("IncludeRepositoryType must be Private or Public");
				else if (pValue->f_String() == "Private")
					IsPrivate = true;
				else if (pValue->f_String() == "Public")
					IsPrivate = false;
				else
					DMibError("Unknown repository type: {}"_f << pValue->f_String());
			}

			return CPolicy
				{
					.m_Name = pName->f_String()
					, .m_RepositoryFilter = CNameFilter(Filters, "IncludeRepository", "ExcludeRepository", "IncludeRepositoryWildcards", "ExcludeRepositoryWildcards")
					, .m_DefaultBranchFilter = CNameFilter(Filters, "IncludeDefaultBranch", "ExcludeDefaultBranch", "IncludeDefaultBranchWildcards", "ExcludeDefaultBranchWildcards")
					, .m_IsPrivate = IsPrivate
					, .m_Policy = fg_ResolveRepositoryPolicy(_Fragments, Sections)
				}
			;
		}
	}

	CStr CGitPolicyManagerActor::fp_PretendDescription() const
	{
		if (mp_bPretend)
			return "Would have: ";
		else
			return "";
	}

	/// Reads and checks every config and policy, and logs in to every provider, before it applies any policy, so a config with an error
	/// changes nothing.
	auto CGitPolicyManagerActor::fp_ApplyPolicies() -> TCFuture<CApplyPoliciesResult>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		auto Auditor = mp_State.f_Auditor();

		auto Providers = CGitHostingProvider::fs_EnumHostingProviders();

		auto const &AppConfig = mp_State.m_ConfigDatabase.m_Data;

		bool bWarnWithoutPolicies = true;
		{
			auto CaptureScope = co_await (g_CaptureExceptions % "Invalid config");
			if (AppConfig.f_IsValid() && !AppConfig.f_IsObject()) // A missing file is invalid
				DMibError("The config must be an object");

			mp_bPretend = fg_BoolSetting(AppConfig, "Pretend", false);
			bWarnWithoutPolicies = fg_BoolSetting(AppConfig, "WarnWithoutPolicies", true);
		}

		// Copies: the config can be reloaded while the hosting providers are awaited
		CEJsonSorted Fragments(EJsonType_Object);
		if (auto pFragments = AppConfig.f_GetMember("PolicyFragments"))
			Fragments = CEJsonSorted::fs_FromCompatible(*pFragments);

		{
			auto CaptureScope = co_await (g_CaptureExceptions % "Invalid PolicyFragments");
			fg_ValidateRepositoryPolicyFragments(Fragments);
		}

		auto pConfigs = AppConfig.f_GetMember("Configs");
		if (!pConfigs)
			co_return {};

		auto ConfigsJson = CEJsonSorted::fs_FromCompatible(*pConfigs);

		TCVector<CConfig> Configs;

		{
			auto CaptureScope = co_await (g_CaptureExceptions % "Invalid Configs");
			if (!ConfigsJson.f_IsArray())
				DMibError("Configs must be an array");
		}

		for (auto &ConfigJson : ConfigsJson.f_Array())
		{
			CStr Where = "Configs[{}]"_f << Configs.f_GetLen();
			auto &Config = Configs.f_Insert();
			CEJsonSorted const *pPolicies = nullptr;

			{
				auto CaptureScope = co_await (g_CaptureExceptions % ("Invalid {}"_f << Where));

				fg_CheckKeys(ConfigJson, {"Provider", "Authentication", "Organizations", "Policies"}, "the config");

				if (auto pProvider = ConfigJson.f_GetMember("Provider"))
				{
					if (!pProvider->f_IsString())
						DMibError("Provider must be a string");

					Config.m_Provider = pProvider->f_String();
				}

				if (!Providers.f_FindEqual(Config.m_Provider))
					DMibError("Could not find '{}' hosting provider"_f << Config.m_Provider);

				// Without a login, listing an organization's public repositories works but applying policies doesn't
				auto pAuthentication = ConfigJson.f_GetMember("Authentication");
				if (!pAuthentication || !pAuthentication->f_IsObject() || pAuthentication->f_Object().f_IsEmpty())
					DMibError("The config needs Authentication");

				Config.m_Authentication = *pAuthentication;

				auto pOrganizations = ConfigJson.f_GetMember("Organizations");
				if (!pOrganizations || !pOrganizations->f_IsStringArray())
					DMibError("The config needs Organizations, an array of organization names");

				Config.m_Organizations = pOrganizations->f_StringArray();

				pPolicies = ConfigJson.f_GetMember("Policies");
				if (pPolicies && !pPolicies->f_IsArray())
					DMibError("Policies must be an array");
			}

			if (!pPolicies)
				continue;

			for (auto &PolicyJson : pPolicies->f_Array())
			{
				CStr PolicyWhere = "{}.Policies[{}]"_f << Where << Config.m_Policies.f_GetLen();
				if (auto pName = PolicyJson.f_IsObject() ? PolicyJson.f_GetMember("Name") : nullptr; pName && pName->f_IsString())
					PolicyWhere = CStr("policy '{}' ({})"_f << pName->f_String() << PolicyWhere);

				auto CaptureScope = co_await (g_CaptureExceptions % ("Invalid {}"_f << PolicyWhere));
				Config.m_Policies.f_Insert(fg_ParsePolicy(PolicyJson, Fragments));
			}
		}

		for (auto &Config : Configs)
		{
			Config.m_HostingProvider = CGitHostingProvider::fs_CreateHostingProvider(*Providers.f_FindEqual(Config.m_Provider));

			// Resolve relative key paths from GitPolicyManager's root directory, regardless of the process working directory.
			if (auto *pApp = Config.m_Authentication.f_IsObject() ? Config.m_Authentication.f_GetMember("App", EEJsonType_Object) : nullptr)
			{
				if (auto *pPrivateKeyFile = pApp->f_GetMember("PrivateKeyFile", EEJsonType_String))
					*pPrivateKeyFile = CFile::fs_GetExpandedPath(pPrivateKeyFile->f_String(), mp_State.m_RootDirectory);
			}

			co_await
				(
					Config.m_HostingProvider(&CGitHostingProvider::f_Login, fg_Move(Config.m_Authentication))
					% ("Could not log in to {} for {}"_f << Config.m_Provider << CStr::fs_Join(Config.m_Organizations, ", "))
				)
			;

			// Listing is where the provider first checks the login. Each config lists again when it applies, after earlier configs' changes.
			co_await
				(
					Config.m_HostingProvider(&CGitHostingProvider::f_GetRepositories, Config.m_Organizations, false)
					% ("Could not list the repositories of {} for {}"_f << Config.m_Provider << CStr::fs_Join(Config.m_Organizations, ", "))
				)
			;
		}

		CApplyPoliciesResult Result;

		TCVector<CGitHostingProvider::CRepository> AllRepositories;
		TCSet<CStr> AllMatchedRepositories;
		TCMap<CStr, TCSet<CStr>> PartlyAppliedRepositories; // Count each repository once per provider, even if several configs match it.

		for (auto &Config : Configs)
		{
			auto Repositories = co_await Config.m_HostingProvider(&CGitHostingProvider::f_GetRepositories, Config.m_Organizations, false);

			TCSet<CStr> MatchedRepositories;

			for (auto &Policy : Config.m_Policies)
			{
				for (auto &Repository : Repositories)
				{
					if (!Policy.f_Matches(Repository))
						continue;

					if (!MatchedRepositories(*Repository.m_Name).f_WasCreated())
						continue;

					if (!co_await fp_ApplyPolicies_Repository(Policy.m_Policy, *Repository.m_Name, Config.m_HostingProvider, Policy.m_Name))
						PartlyAppliedRepositories[Config.m_Provider][*Repository.m_Name];
				}
			}

			AllMatchedRepositories += MatchedRepositories;
			AllRepositories.f_Insert(Repositories);
		}

		for (auto &Repositories : PartlyAppliedRepositories)
			Result.m_nRepositoriesPartlyApplied += Repositories.f_GetLen();

		if (bWarnWithoutPolicies)
		{
			TCSet<CStr> WarnedRepositories;
			CStr WithoutPolicy;
			for (auto &Repository : AllRepositories)
			{
				if (!Repository.m_Name || AllMatchedRepositories.f_FindEqual(*Repository.m_Name))
					continue;

				if (!WarnedRepositories(*Repository.m_Name).f_WasCreated())
					continue;

				++Result.m_nRepositoriesWithoutPolicy;

				fg_AddStrSep
					(
						WithoutPolicy
						, "{}\n"
						"    private       : {}\n"
						"    default branch: {}"_f
						<< *Repository.m_Name
						<< (Repository.m_IsPrivate && *Repository.m_IsPrivate ? "true" : "false")
						<< (Repository.m_DefaultBranch ? *Repository.m_DefaultBranch : CStr("-"))
						, "\n"
					)
				;
			}

			if (!WithoutPolicy.f_IsEmpty())
				Auditor.f_Warning("The following repositories have no policy:\n{}"_f << WithoutPolicy);
		}

		co_return Result;
	}

	/// Returns false if the policy skipped a listed generic ruleset to avoid losing settings.
	TCFuture<bool> CGitPolicyManagerActor::fp_ApplyPolicies_Repository(CEJsonSorted _Policy, CStr _Repository, NConcurrency::TCActor<CGitHostingProvider> _HostingProvider, CStr _PolicyName)
	{
		co_await ECoroutineFlag_CaptureExceptions;

		bool bAllApplied = true;

		if (auto pRepositorySettings = _Policy.f_GetMember("RepositorySettings"))
			co_await fp_ApplyPolicies_RepositorySettings(*pRepositorySettings, _Repository, _HostingProvider, _PolicyName);

		if (auto pPermissions = _Policy.f_GetMember("Permissions"))
			co_await fp_ApplyPolicies_Permissions(*pPermissions, _Repository, _HostingProvider, _PolicyName);

		if (_Policy.f_GetMember("BranchProtection") || _Policy.f_GetMember("GenericRules") || _Policy.f_GetMember("RemoveOther"))
			bAllApplied = co_await fp_ApplyPolicies_Rules(_Policy, _Repository, _HostingProvider, _PolicyName);

		if (auto pGenericRules = _Policy.f_GetMember("ActionsSettings"))
			co_await fp_ApplyPolicies_ActionsSettings(*pGenericRules, _Repository, _HostingProvider, _PolicyName);

		co_return bAllApplied;
	}
}
