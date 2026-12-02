// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProvider_GitHub.h"

#include <Mib/Cryptography/PublicCrypto>
#include <Mib/Encoding/Base64>
#include <Mib/Encoding/JsonShortcuts>

namespace NMib::NGit
{
	namespace
	{
		// GitHub rejects an App JWT that expires more than 10 minutes out, or that is issued ahead of its own clock
		constexpr uint64 gc_AppJwtBackdateSeconds = 60;
		constexpr uint64 gc_AppJwtLifetimeSeconds = 540;

		// An installation token lives for an hour. Renewing it this early means a request that starts with it finishes before it expires.
		constexpr fp64 gc_AccessTokenRenewMargin = 300.0;

		template <typename tf_CSource>
		CStr fg_Base64UrlEncode(tf_CSource const &_Source)
		{
			return fg_Base64Encode(_Source).f_TrimRight("=").f_ReplaceChar('+', '-').f_ReplaceChar('/', '_');
		}
	}

	/// The JSON Web Token a GitHub App authenticates its own API calls with: RS256 over the App ID with the DER private key, issued a
	/// minute before _Now to allow for clock drift
	CStr CGitHostingProvider_GitHub::fs_CreateAppJwt(CStr const &_AppID, CSecureByteVector const &_PrivateKey, NTime::CTime const &_Now)
	{
		uint64 Now = NTime::CTimeConvert(_Now).f_UnixSeconds();

		CJsonSorted Header =
			{
				"alg"_j= "RS256"
				, "typ"_j= "JWT"
			}
		;

		CJsonSorted Payload =
			{
				"iat"_j= int64(Now - gc_AppJwtBackdateSeconds)
				, "exp"_j= int64(Now + gc_AppJwtLifetimeSeconds)
				, "iss"_j= _AppID
			}
		;

		CStr SigningInput = "{}.{}"_f << fg_Base64UrlEncode(Header.f_ToString(nullptr)) << fg_Base64UrlEncode(Payload.f_ToString(nullptr));

		CSecureByteVector ToSign;
		ToSign.f_Insert((uint8 const *)SigningInput.f_GetStr(), SigningInput.f_GetLen());

		auto Signature = NCryptography::CPublicCrypto::fs_SignMessageRawSignature(ToSign, _PrivateKey, NCryptography::EDigestType_SHA256);

		return "{}.{}"_f << SigningInput << fg_Base64UrlEncode(Signature);
	}

	/// An API call authenticated as the GitHub App itself rather than as one of its installations. Only GET and POST are needed; a POST
	/// sends _PostBody, or an empty object when it is unset.
	auto CGitHostingProvider_GitHub::fp_AppApi(CHttpClientActor::EMethod _Method, CStr _Path, CStr _ErrorDescription, uint32 _ExpectedStatus, CJsonSorted _PostBody) -> TCFuture<CJsonSorted>
	{
		DMibRequire(!_Path.f_StartsWith("/"));
		DMibRequire(_Method == CHttpClientActor::EMethod_GET || _Method == CHttpClientActor::EMethod_POST);

		if (!mp_AppLogin)
			co_return DMibErrorInstance("{}: not logged in as a GitHub App"_f << _ErrorDescription);

		auto AppID = mp_AppLogin->m_AppID;
		auto PrivateKey = mp_AppLogin->m_PrivateKey;
		{
			// Signed again for each attempt, since waits for rate limits can outlast a token
			auto CaptureScope = co_await (g_CaptureExceptions % CStr("{}: could not sign the GitHub App token"_f << _ErrorDescription));
			fs_CreateAppJwt(AppID, PrivateKey, NTime::CTime::fs_NowUTC());
		}

		CStr Url = NWeb::NHTTP::CUrl("https://api.github.com/{}"_f << _Path).f_Encode();

		if (_Method == CHttpClientActor::EMethod_POST && !_PostBody.f_IsValid())
			_PostBody = CJsonSorted(EJsonType_Object);

		auto Result = co_await fp_Request
			(
				_Method == CHttpClientActor::EMethod_POST ? CGitHubRequestLimiter::mc_WritePoints : CGitHubRequestLimiter::mc_ReadPoints
				, ERequestAuthorization::mc_Caller
				, ERequestApi::mc_Rest
				, _Method == CHttpClientActor::EMethod_POST ? ERequestIdempotency::mc_NotIdempotent : ERequestIdempotency::mc_Idempotent
				, [this, _Method, Url, _PostBody, AppID, PrivateKey](CStr const &_Authorization)
				{
					auto Headers = fsp_WithAuthorization(fsp_GetPublicRestHeaders(), "Bearer {}"_f << fs_CreateAppJwt(AppID, PrivateKey, NTime::CTime::fs_NowUTC()));

					if (_Method == CHttpClientActor::EMethod_POST)
						return mp_HttpClientActor(&CHttpClientActor::f_Post, Url, Headers, _PostBody).f_Call();

					return mp_HttpClientActor(&CHttpClientActor::f_Get, Url, Headers).f_Call();
				}
			)
		;

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub App request"_f << _ErrorDescription, Result, {});

		auto CaptureScope = co_await g_CaptureExceptions;

		co_return CJsonSorted::fs_FromString(Result.m_Body);
	}

	/// Returns the token of the login the call started under. When logged in as a GitHub App, creates a new installation token first if
	/// the current one is missing or about to expire. Callers use the returned token instead of reading mp_Token after the call, since a
	/// later login can replace mp_Token before they resume.
	auto CGitHostingProvider_GitHub::fp_EnsureAccessToken() -> TCFuture<CAccessToken>
	{
		uint64 LoginGeneration = mp_LoginGeneration;
		auto fCurrentToken = [&]() -> CAccessToken
			{
				CAccessToken AccessToken;
				AccessToken.m_Token = mp_Token;
				if (mp_AppLogin)
					AccessToken.m_Expires = mp_AppLogin->m_TokenExpires;

				return AccessToken;
			}
		;

		while (true)
		{
			if (!mp_AppLogin)
				co_return fCurrentToken();

			auto RenewTime = NTime::CTime::fs_NowUTC() + NTime::CTimeSpanConvert::fs_CreateSpanFromSeconds(gc_AccessTokenRenewMargin);
			if (mp_Token && mp_AppLogin->m_TokenExpires.f_IsValid() && RenewTime < mp_AppLogin->m_TokenExpires)
				co_return fCurrentToken();

			if (!mp_AccessTokenRenewalWaiters)
				break;

			// Calls that need a token while one is being created wait for that one instead of each creating another. A renewal for a
			// login that a later login replaced fails, so a call made after the later login checks again once that renewal ends. Only one
			// renewal runs at a time, so such a call waits for the stale renewal. That adds at most the request the stale renewal has in
			// flight, which the HTTP client's stall timeout bounds, and its connection retry waits: rate limit waits hold every request of
			// the shared limiter, a renewal for the later login too, and fp_Request fails the stale renewal before it sends again.
			bool bRenewalForCurrentLogin = mp_AccessTokenRenewalLoginGeneration == mp_LoginGeneration;

			TCPromiseFuturePair<void> Pair;
			auto Future = fg_Move(Pair.m_Future);
			mp_AccessTokenRenewalWaiters->f_Insert(fg_Move(Pair.m_Promise));
			auto RenewalResult = co_await fg_Move(Future).f_Wrap();

			// The call must not go on with the credentials of a login that replaced the one it started under.
			if (mp_LoginGeneration != LoginGeneration)
				co_return DMibErrorInstance("The GitHub login changed while the call waited for an installation token");

			if (bRenewalForCurrentLogin)
			{
				if (!RenewalResult)
					co_return RenewalResult.f_GetException();

				co_return fCurrentToken();
			}
		}

		mp_AccessTokenRenewalLoginGeneration = mp_LoginGeneration;
		mp_AccessTokenRenewalWaiters.f_CreateNew();
		auto Result = co_await fp_RenewAccessToken().f_Wrap();

		auto Waiters = fg_Move(*mp_AccessTokenRenewalWaiters);
		mp_AccessTokenRenewalWaiters.f_Clear();
		for (auto &Promise : Waiters)
		{
			if (Result)
				Promise.f_SetResult();
			else
				Promise.f_SetException(Result.f_GetException());
		}

		if (!Result)
			co_return Result.f_GetException();

		if (mp_LoginGeneration != LoginGeneration)
			co_return DMibErrorInstance("The GitHub login changed while the call waited for an installation token");

		co_return fCurrentToken();
	}

	/// Returns the installation ID selected by the App login. If the login selects no installation, the function requires _FallbackOwner
	/// and looks up _FallbackOwner/_FallbackRepository, or the organization _FallbackOwner when _FallbackRepository is empty. An
	/// installation found from these parameters must have an account login that matches _FallbackOwner.
	/// An ID resolved from request parameters is local to that request because a later request can select a different installation.
	TCFuture<CStr> CGitHostingProvider_GitHub::fp_InstallationID(CStr _FallbackOwner, CStr _FallbackRepository)
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("Not logged in as a GitHub App");

		if (!mp_AppLogin->m_InstallationID.f_IsEmpty())
			co_return mp_AppLogin->m_InstallationID;

		uint64 LoginGeneration = mp_LoginGeneration;
		bool bFromLogin = true;

		CStr Path;
		CStr Target;
		if (mp_AppLogin->m_Repository)
		{
			Target = mp_AppLogin->m_Repository;
			Path = "repos/{}/installation"_f << Target;
		}
		else if (mp_AppLogin->m_Owner)
		{
			Target = mp_AppLogin->m_Owner;
			Path = "orgs/{}/installation"_f << Target;
		}
		else if (_FallbackOwner)
		{
			bFromLogin = false;
			Target = _FallbackRepository ? CStr("{}/{}"_f << _FallbackOwner << _FallbackRepository) : _FallbackOwner;

			auto CaptureScope = co_await g_CaptureExceptions;
			Path = fs_FallbackInstallationPath(_FallbackOwner, _FallbackRepository);
		}
		else
			co_return DMibErrorInstance("The GitHub App login has no InstallationID, Repository or Owner to find the installation from");

		// The lookup doesn't follow redirects, so a renamed repository must be configured with its current owner and name.
		auto Installation = co_await fp_AppApi(CHttpClientActor::EMethod_GET, Path, "Failed to find the GitHub App installation for {}"_f << Target, 200);

		if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
			co_return DMibErrorInstance("The GitHub login changed while the GitHub App installation was being looked up");

		uint64 ID = fsp_GetJsonUnsigned(Installation, "id");
		if (!ID)
			co_return DMibErrorInstance("GitHub returned no installation id for the GitHub App on {}"_f << Target);

		CStr InstallationID = "{}"_f << ID;

		if (!bFromLogin)
		{
			CStr Account;
			if (auto *pAccount = Installation.f_GetMember("account", EJsonType_Object))
				Account = fsp_GetJsonString(*pAccount, "login");

			// An absent account login would bypass owner verification because fs_CheckAccessTokenOwner skips comparisons with empty names.
			if (Account.f_IsEmpty())
				co_return DMibErrorInstance("GitHub returned no account login for the GitHub App installation on {}"_f << Target);

			if (auto pError = fs_CheckAccessTokenOwner(_FallbackOwner, Account))
				co_return fg_Move(pError);
		}
		else
		{
			// The login keeps the first installation a lookup finds, also when lookups overlap a reinstall or a move of the name to another
			// account, since a call checks the owner of the cached installation and reads the cached ID again to create its token. After the
			// App is reinstalled on the same account, a new login finds the new installation.
			if (mp_AppLogin->m_InstallationID.f_IsEmpty())
			{
				mp_AppLogin->m_InstallationID = InstallationID;
				mp_AppLogin->m_InstallationTargetType = fsp_GetJsonString(Installation, "target_type");
			}

			co_return mp_AppLogin->m_InstallationID;
		}

		co_return InstallationID;
	}

	/// Returns the installation lookup path for _Owner/_Repository, or for the organization _Owner when _Repository is empty.
	/// Throws for empty path segments, dot segments, or characters outside ASCII letters, digits, '-', '_' and '.'. These checks keep
	/// request data within the intended endpoint.
	CStr CGitHostingProvider_GitHub::fs_FallbackInstallationPath(CStr const &_Owner, CStr const &_Repository)
	{
		auto fCheckName = [](CStr const &_Name, ch8 const *_pKind)
			{
				bool bValid = !_Name.f_IsEmpty() && _Name != "." && _Name != "..";
				for (aint iChar = 0; bValid && iChar < _Name.f_GetLen(); ++iChar)
				{
					ch8 Char = _Name[iChar];
					bValid = (Char >= 'a' && Char <= 'z') || (Char >= 'A' && Char <= 'Z') || (Char >= '0' && Char <= '9') || Char == '-' || Char == '_' || Char == '.';
				}

				if (!bValid)
					DMibError("'{}' isn't a valid GitHub {} name"_f << _Name << _pKind);
			}
		;

		fCheckName(_Owner, "owner");
		if (_Repository.f_IsEmpty())
			return "orgs/{}/installation"_f << _Owner;

		fCheckName(_Repository, "repository");
		return "repos/{}/{}/installation"_f << _Owner << _Repository;
	}

	/// Compares account names case-insensitively, as GitHub does. An empty name skips the comparison.
	CExceptionPointer CGitHostingProvider_GitHub::fs_CheckAccessTokenOwner(CStr const &_RequestOwner, CStr const &_InstallationOwner)
	{
		if (_RequestOwner.f_IsEmpty() || _InstallationOwner.f_IsEmpty() || _RequestOwner.f_CmpNoCase(_InstallationOwner) == 0)
			return nullptr;

		return DMibErrorInstance("The access token request is for the owner '{}', but the GitHub App login's installation belongs to '{}'"_f << _RequestOwner << _InstallationOwner);
	}

	/// GitHub cannot restrict an enterprise installation token to particular repositories or permissions.
	CExceptionPointer CGitHostingProvider_GitHub::fs_CheckAccessTokenScope(bool _bScoped, CStr const &_InstallationTargetType)
	{
		if (!_bScoped || _InstallationTargetType.f_CmpNoCase("Enterprise") != 0)
			return nullptr;

		return DMibErrorInstance
			(
				"The access token request limits repositories or permissions, but the GitHub App login's installation is an enterprise installation, "
				"whose tokens GitHub can't limit"
			)
		;
	}

	/// Looks up the installation identified by m_InstallationID and caches its target type for scope checks, even when GitHub supplies
	/// no account login. Returns the target type and any account login. Another login can replace or clear mp_AppLogin before the
	/// caller resumes, so use the returned values when the await completes.
	auto CGitHostingProvider_GitHub::fp_LookUpLoginInstallation() -> TCFuture<CLoginInstallation>
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("Not logged in as a GitHub App");

		uint64 LoginGeneration = mp_LoginGeneration;
		CStr InstallationID = mp_AppLogin->m_InstallationID;

		auto Installation = co_await fp_AppApi
			(
				CHttpClientActor::EMethod_GET
				, "app/installations/{}"_f << InstallationID
				, "Failed to get the GitHub App installation {}"_f << InstallationID
				, 200
			)
		;

		if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
			co_return DMibErrorInstance("The GitHub login changed while the GitHub App installation was being looked up");

		CStr TargetType = fsp_GetJsonString(Installation, "target_type");
		if (TargetType.f_IsEmpty())
			co_return DMibErrorInstance("GitHub returned no target type for the GitHub App installation {}"_f << InstallationID);

		mp_AppLogin->m_InstallationTargetType = TargetType;

		CLoginInstallation LoginInstallation;
		LoginInstallation.m_TargetType = TargetType;

		if (auto *pAccount = Installation.f_GetMember("account", EJsonType_Object))
			LoginInstallation.m_Owner = fsp_GetJsonString(*pAccount, "login");

		co_return fg_Move(LoginInstallation);
	}

	/// Fetches the installation account login on each call because the account can be renamed. Returns an empty string when the
	/// App login selects no installation and fails if the selected installation has no account login, as with enterprise installations.
	TCFuture<CStr> CGitHostingProvider_GitHub::fp_InstallationOwner()
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("Not logged in as a GitHub App");

		if (!mp_AppLogin->m_InstallationID && !mp_AppLogin->m_Repository && !mp_AppLogin->m_Owner)
			co_return {};

		uint64 LoginGeneration = mp_LoginGeneration;
		CStr InstallationID = co_await fp_InstallationID({}, {});

		// The installation lookup reads the current login, so it must not run for a login that replaced this one.
		if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
			co_return DMibErrorInstance("The GitHub login changed while the GitHub App installation was being looked up");

		auto LoginInstallation = co_await fp_LookUpLoginInstallation();

		if (LoginInstallation.m_Owner.f_IsEmpty())
			co_return DMibErrorInstance("GitHub returned no account login for the GitHub App installation {} of type {}"_f << InstallationID << LoginInstallation.m_TargetType);

		co_return fg_Move(LoginInstallation.m_Owner);
	}

	/// Rejects scope limits for the login's enterprise installation. Call after fp_InstallationID resolves the installation. While
	/// the login stays current, an empty cached ID means the request selected the installation. That lookup requires a nonempty
	/// account login that matches the requested owner.
	TCFuture<void> CGitHostingProvider_GitHub::fp_CheckLoginInstallationScope(bool _bScoped)
	{
		if (!_bScoped || !mp_AppLogin || mp_AppLogin->m_InstallationID.f_IsEmpty())
			co_return {};

		CStr TargetType = mp_AppLogin->m_InstallationTargetType;
		if (TargetType.f_IsEmpty())
			TargetType = (co_await fp_LookUpLoginInstallation()).m_TargetType;

		if (auto pError = fs_CheckAccessTokenScope(_bScoped, TargetType))
			co_return fg_Move(pError);

		co_return {};
	}

	/// An unset _Permissions keeps the installation permissions. When supplied, _Permissions must be an object mapping permission
	/// names to string levels.
	CExceptionPointer CGitHostingProvider_GitHub::fs_CheckAccessTokenPermissions(CJsonSorted const &_Permissions)
	{
		if (!_Permissions.f_IsValid())
			return nullptr;

		if (!_Permissions.f_IsObject())
			return DMibErrorInstance("The access token request's permissions must be an object of permission names to levels, such as {\"contents\": \"read\"}");

		for (auto &Permission : _Permissions.f_Object())
		{
			if (!Permission.f_Value().f_IsString())
				return DMibErrorInstance("The access token request's permission '{}' needs a level such as \"read\""_f << Permission.f_Name());
		}

		return nullptr;
	}

	/// Creates a new installation token for the GitHub App login
	TCFuture<void> CGitHostingProvider_GitHub::fp_RenewAccessToken()
	{
		uint64 LoginGeneration = mp_LoginGeneration;
		auto fLoginChanged = [&]
			{
				return mp_LoginGeneration != LoginGeneration || !mp_AppLogin;
			}
		;

		CStr InstallationID = co_await fp_InstallationID({}, {});

		// The token request signs with the current login, which must be the login the installation was looked up for.
		if (fLoginChanged())
			co_return DMibErrorInstance("The GitHub login changed while the GitHub App installation was being looked up");

		auto Token = co_await fp_AppApi(CHttpClientActor::EMethod_POST, "app/installations/{}/access_tokens"_f << InstallationID, "Failed to create a GitHub App installation token", 201);

		CStr NewToken = fsp_GetJsonString(Token, "token");
		NTime::CTime Expires = fsp_GetJsonTime(Token, "expires_at");
		if (NewToken.f_IsEmpty() || !Expires.f_IsValid())
			co_return DMibErrorInstance("GitHub returned no installation token or expiry for the GitHub App");

		// A login while the token was being created replaced this App or installation, so the token belongs to no one
		if (fLoginChanged())
			co_return DMibErrorInstance("The GitHub login changed while a GitHub App installation token was being created");

		mp_AppLogin->m_InstallationID = InstallationID;
		mp_AppLogin->m_TokenExpires = Expires;
		mp_Token = NewToken;

		co_return {};
	}

	CJsonSorted CGitHostingProvider_GitHub::fs_RestrictedAccessTokenJson(CRestrictedAccessTokenRequest const &_Request)
	{
		CJsonSorted Json(EJsonType_Object);

		if (!_Request.m_Permissions.f_IsEmpty())
		{
			auto &Permissions = Json["permissions"];
			Permissions = CJsonSorted(EJsonType_Object);
			for (auto &Level : _Request.m_Permissions)
				Permissions[_Request.m_Permissions.fs_GetKey(Level)] = Level;
		}

		if (!_Request.m_Repositories.f_IsEmpty())
		{
			auto &Repositories = Json["repositories"];
			Repositories = CJsonSorted(EJsonType_Array);
			for (auto &Repository : _Request.m_Repositories)
				Repositories.f_Insert(Repository);
		}

		return Json;
	}

	/// Returns a token for the caller to use with the installation selected by the App login. The provider uses its own token when
	/// it authenticates as an installation. Each nonempty list limits the token to the specified permissions or repositories.
	/// An empty list retains all installation permissions or repositories, respectively. GitHub rejects permissions outside the
	/// installation grant. Enterprise installations support only unrestricted tokens.
	auto CGitHostingProvider_GitHub::f_CreateRestrictedAccessToken(CRestrictedAccessTokenRequest _Request) -> TCFuture<CAccessToken>
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("A restricted access token needs a GitHub App login");

		uint64 LoginGeneration = mp_LoginGeneration;

		// The installation lookups and the token request read the current login, so none of them may run for a login that replaced this one.
		auto OnResume = co_await fg_OnResume
			(
				[&]() -> CExceptionPointer
				{
					if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
						return DMibErrorInstance("The GitHub login changed while a restricted GitHub App installation token was being created");

					return {};
				}
			)
		;

		CStr InstallationID = co_await fp_InstallationID({}, {});

		co_await fp_CheckLoginInstallationScope(!_Request.m_Permissions.f_IsEmpty() || !_Request.m_Repositories.f_IsEmpty());

		auto Token = co_await fp_AppApi
			(
				CHttpClientActor::EMethod_POST
				, "app/installations/{}/access_tokens"_f << InstallationID
				, "Failed to create a restricted GitHub App installation token"
				, 201
				, fs_RestrictedAccessTokenJson(_Request)
			)
		;

		CAccessToken AccessToken;
		AccessToken.m_Token = fsp_GetJsonString(Token, "token");
		AccessToken.m_Expires = fsp_GetJsonTime(Token, "expires_at");
		if (AccessToken.m_Token.f_IsEmpty() || !AccessToken.m_Expires.f_IsValid())
			co_return DMibErrorInstance("GitHub returned no installation token or expiry for the restricted GitHub App token");

		co_return fg_Move(AccessToken);
	}

	auto CGitHostingProvider_GitHub::f_GetAccessToken() -> TCFuture<CAccessToken>
	{
		co_return co_await fp_EnsureAccessToken();
	}

	/// Returns an installation token for the caller with optional repository and permission limits. The provider uses its own token when
	/// it authenticates as an installation. If the login selects no installation, _Request.m_Owner identifies the first
	/// repository's owner or, with an empty repository list, the organization.
	/// For a login-selected installation, a supplied owner must match the current account login. Leave the owner empty when GitHub
	/// returns no account login. Requests for the login's enterprise installation require an unrestricted token.
	/// Each call sends its request at once, so callers that create many tokens bound how many they request at the same time.
	auto CGitHostingProvider_GitHub::f_CreateAccessToken(CCreateAccessToken _Request) -> TCFuture<CAccessToken>
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("Creating a GitHub access token needs a GitHub App login");

		// An unset permission level would throw on the HTTP client actor when it serializes the request body.
		if (auto pError = fs_CheckAccessTokenPermissions(_Request.m_Permissions))
			co_return fg_Move(pError);

		uint64 LoginGeneration = mp_LoginGeneration;

		// The installation lookups and the token request read the current login, so none of them may run for a login that replaced this one.
		// The installation ID and the JWT must come from the same login, and the App credentials can be replaced while GitHub issues the token.
		auto OnResume = co_await fg_OnResume
			(
				[&]() -> CExceptionPointer
				{
					if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
						return DMibErrorInstance("The GitHub login changed while a GitHub App installation token was being created");

					return {};
				}
			)
		;

		if (_Request.m_Owner)
		{
			CStr InstallationOwner = co_await fp_InstallationOwner();
			if (auto pError = fs_CheckAccessTokenOwner(_Request.m_Owner, InstallationOwner))
				co_return fg_Move(pError);
		}

		CStr FirstRepository = _Request.m_Repositories.f_IsEmpty() ? CStr() : _Request.m_Repositories[0];
		CStr InstallationID = co_await fp_InstallationID(_Request.m_Owner, FirstRepository);

		co_await fp_CheckLoginInstallationScope(!_Request.m_Repositories.f_IsEmpty() || _Request.m_Permissions.f_IsObject());

		CJsonSorted Body(EJsonType_Object);
		if (!_Request.m_Repositories.f_IsEmpty())
		{
			auto &Repositories = Body["repositories"];
			for (auto &Repository : _Request.m_Repositories)
				Repositories.f_Insert(Repository);
		}

		if (_Request.m_Permissions.f_IsObject())
			Body["permissions"] = fg_Move(_Request.m_Permissions);

		auto Token = co_await fp_AppApi
			(
				CHttpClientActor::EMethod_POST
				, "app/installations/{}/access_tokens"_f << InstallationID
				, "Failed to create a GitHub App installation token"
				, 201
				, fg_Move(Body)
			)
		;

		CAccessToken AccessToken;
		AccessToken.m_Token = fsp_GetJsonString(Token, "token");
		AccessToken.m_Expires = fsp_GetJsonTime(Token, "expires_at");
		if (AccessToken.m_Token.f_IsEmpty() || !AccessToken.m_Expires.f_IsValid())
			co_return DMibErrorInstance("GitHub returned no installation token or expiry for the GitHub App");

		co_return fg_Move(AccessToken);
	}

	/// Lists repositories accessible to the provider's installation token, following GitHub's pagination.
	/// The result includes only entries with a nonempty string name.
	auto CGitHostingProvider_GitHub::f_ListInstallationRepositories() -> TCFuture<TCVector<CInstallationRepository>>
	{
		uint64 LoginGeneration = mp_LoginGeneration;

		auto Result = co_await fp_RestApi("installation/repositories", "Failed to list the repositories of the GitHub App installation", {}, 0, 200, "repositories");

		// fp_RestApi checks the login before requesting each page. The final response can arrive after the login changes.
		if (mp_LoginGeneration != LoginGeneration)
			co_return DMibErrorInstance("The GitHub login changed while the repositories of the GitHub App installation were being listed");

		auto CaptureScope = co_await g_CaptureExceptions;

		TCVector<CInstallationRepository> Repositories;
		for (auto &Repository : fsp_GetJsonArray(Result, "repositories"))
		{
			CStr Name = fsp_GetJsonString(Repository, "name");
			if (Name.f_IsEmpty())
				continue;

			auto &Entry = Repositories.f_Insert();
			Entry.m_Name = fg_Move(Name);
			Entry.m_CloneUrl = fsp_GetJsonString(Repository, "clone_url");
			Entry.m_WebUrl = fsp_GetJsonString(Repository, "html_url");
			if (auto *pOwner = Repository.f_GetMember("owner", EJsonType_Object))
				Entry.m_Owner = fsp_GetJsonString(*pOwner, "login");
		}

		co_return fg_Move(Repositories);
	}

	/// The bot user GitHub acts as for the App's installations, `<app-slug>[bot]`, which is the author of what the App creates
	auto CGitHostingProvider_GitHub::fp_GetAppUser() -> TCFuture<CUser>
	{
		auto App = co_await fp_AppApi(CHttpClientActor::EMethod_GET, "app", "Failed to get the authenticated GitHub App", 200);

		CStr Slug = fsp_GetJsonString(App, "slug");
		if (Slug.f_IsEmpty())
			co_return DMibErrorInstance("GitHub returned no slug for the authenticated GitHub App");

		// The bot lookup authenticates with an installation token, as other REST calls do, so a login that selects no installation can't make it.
		auto BotUser = co_await fp_RestApi("users/{}[bot]"_f << Slug, "Failed to get the GitHub user of the GitHub App {}"_f << Slug);

		CUser User;
		User.m_Login = fsp_GetJsonString(BotUser, "login");
		User.m_ID = "{}"_f << fsp_GetJsonUnsigned(BotUser, "id");
		User.m_Name = fsp_GetJsonString(App, "name");

		co_return fg_Move(User);
	}
}
