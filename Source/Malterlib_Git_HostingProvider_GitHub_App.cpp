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

	/// Creates a new installation token when logged in as a GitHub App and the current one is missing or about to expire
	TCFuture<void> CGitHostingProvider_GitHub::fp_EnsureAccessToken()
	{
		if (!mp_AppLogin)
			co_return {};

		auto RenewTime = NTime::CTime::fs_NowUTC() + NTime::CTimeSpanConvert::fs_CreateSpanFromSeconds(gc_AccessTokenRenewMargin);
		if (mp_Token && mp_AppLogin->m_TokenExpires.f_IsValid() && RenewTime < mp_AppLogin->m_TokenExpires)
			co_return {};

		// Calls that need a token while one is being created wait for that one instead of each creating another
		if (mp_AccessTokenRenewalWaiters)
		{
			TCPromiseFuturePair<void> Pair;
			auto Future = fg_Move(Pair.m_Future);
			mp_AccessTokenRenewalWaiters->f_Insert(fg_Move(Pair.m_Promise));
			co_await fg_Move(Future);
			co_return {};
		}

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

		co_return {};
	}

	/// The installation of the GitHub App login, looked up from its repository the first time when the login didn't name it
	TCFuture<CStr> CGitHostingProvider_GitHub::fp_InstallationID()
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("Not logged in as a GitHub App");

		if (!mp_AppLogin->m_InstallationID.f_IsEmpty())
			co_return mp_AppLogin->m_InstallationID;

		uint64 LoginGeneration = mp_LoginGeneration;
		CStr Repository = mp_AppLogin->m_Repository;
		auto Installation = co_await fp_AppApi
			(
				CHttpClientActor::EMethod_GET
				, "repos/{}/installation"_f << Repository
				, "Failed to find the GitHub App installation for {}"_f << Repository
				, 200
			)
		;

		if (mp_LoginGeneration != LoginGeneration || !mp_AppLogin)
			co_return DMibErrorInstance("The GitHub login changed while the GitHub App installation was being looked up");

		uint64 ID = fsp_GetJsonUnsigned(Installation, "id");
		if (!ID)
			co_return DMibErrorInstance("GitHub returned no installation id for the GitHub App on {}"_f << Repository);

		mp_AppLogin->m_InstallationID = "{}"_f << ID;

		co_return mp_AppLogin->m_InstallationID;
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

		CStr InstallationID = co_await fp_InstallationID();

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

	/// A new installation token with at most the permissions and repositories of _Request. GitHub refuses a permission the installation
	/// doesn't have. The provider keeps using its own token.
	auto CGitHostingProvider_GitHub::f_CreateRestrictedAccessToken(CRestrictedAccessTokenRequest _Request) -> TCFuture<CAccessToken>
	{
		if (!mp_AppLogin)
			co_return DMibErrorInstance("A restricted access token needs a GitHub App login");

		CStr InstallationID = co_await fp_InstallationID();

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
		co_await fp_EnsureAccessToken();

		CAccessToken AccessToken;
		AccessToken.m_Token = mp_Token;
		if (mp_AppLogin)
			AccessToken.m_Expires = mp_AppLogin->m_TokenExpires;

		co_return fg_Move(AccessToken);
	}

	/// The bot user GitHub acts as for the App's installations, `<app-slug>[bot]`, which is the author of what the App creates
	auto CGitHostingProvider_GitHub::fp_GetAppUser() -> TCFuture<CUser>
	{
		auto App = co_await fp_AppApi(CHttpClientActor::EMethod_GET, "app", "Failed to get the authenticated GitHub App", 200);

		CStr Slug = fsp_GetJsonString(App, "slug");
		if (Slug.f_IsEmpty())
			co_return DMibErrorInstance("GitHub returned no slug for the authenticated GitHub App");

		auto BotUser = co_await fp_RestApi("users/{}[bot]"_f << Slug, "Failed to get the GitHub user of the GitHub App {}"_f << Slug);

		CUser User;
		User.m_Login = fsp_GetJsonString(BotUser, "login");
		User.m_ID = "{}"_f << fsp_GetJsonUnsigned(BotUser, "id");
		User.m_Name = fsp_GetJsonString(App, "name");

		co_return fg_Move(User);
	}
}
