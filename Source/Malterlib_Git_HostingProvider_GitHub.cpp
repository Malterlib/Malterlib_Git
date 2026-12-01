// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProvider_GitHub.h"

#include <Mib/Cryptography/PublicCrypto>
#include <Mib/Encoding/JsonShortcuts>
#include <Mib/File/File>

namespace NMib::NGit
{
	namespace
	{
		TCOptional<CStr> fg_UnrecognizedKey(CEJsonSorted const &_Object, TCSet<CStr> const &_Keys)
		{
			for (auto &Member : _Object.f_Object())
			{
				if (!_Keys.f_FindEqual(Member.f_Name()))
					return Member.f_Name();
			}

			return {};
		}
	}

	/// _LoginDetails is {"Token": "..."} for a token GitHub issued to a user, or a GitHub App installation:
	/// {"App": {"AppID": "...", "PrivateKey": "<PEM>", "InstallationID": "..."}}. Supply "PrivateKeyFile" in place of "PrivateKey" to read the PEM from disk.
	/// "AppID" and "InstallationID" can also be integers.
	/// The App selects its installation by "InstallationID", then by "Repository" ("owner/name"), then by organization "Owner".
	/// Token renewal requires one of those fields. To reuse an installation token, supply "Token" and the date "TokenExpires" beside
	/// "App". The provider reuses the token while its remaining lifetime exceeds gc_AccessTokenRenewMargin seconds. The token must be an
	/// unrestricted token of the installation, as the renewed ones are.
	/// Only the most recent login attempt can change the credentials. If it fails, the provider is logged out.
	TCFuture<void> CGitHostingProvider_GitHub::f_Login(CEJsonSorted _LoginDetails)
	{
		uint64 LoginAttempt = ++mp_LoginAttempts;

		// Requests continue using the current credentials while the key file is read.
		auto Login = co_await fp_PrepareLogin(fg_Move(_LoginDetails)).f_Wrap();

		if (LoginAttempt != mp_LoginAttempts)
			co_return DMibErrorInstance("A later login replaced this one while it read the GitHub App private key file");

		++mp_LoginGeneration;
		mp_Token.f_Clear();
		mp_AppLogin.f_Clear();

		if (!Login)
			co_return Login.f_GetException();

		mp_Token = fg_Move(Login->m_Token);
		mp_AppLogin = fg_Move(Login->m_AppLogin);

		co_return {};
	}

	auto CGitHostingProvider_GitHub::fp_PrepareLogin(CEJsonSorted _LoginDetails) -> TCFuture<CPreparedLogin>
	{
		CPreparedLogin Login;
		if (!_LoginDetails.f_IsValid() || _LoginDetails.f_IsNull())
			co_return fg_Move(Login);

		if (!_LoginDetails.f_IsObject())
			co_return DMibErrorInstance("The GitHub login details must be an object");

		if (auto UnrecognizedKey = fg_UnrecognizedKey(_LoginDetails, {"Token", "TokenExpires", "App"}))
			co_return DMibErrorInstance("Unrecognized key '{}' in the GitHub login details"_f << *UnrecognizedKey);

		if (auto *pToken = _LoginDetails.f_GetMember("Token"))
		{
			if (!pToken->f_IsString())
				co_return DMibErrorInstance("The GitHub login Token must be a string");

			Login.m_Token = pToken->f_String();
		}

		if (auto *pExpires = _LoginDetails.f_GetMember("TokenExpires"); pExpires && !pExpires->f_IsDate())
			co_return DMibErrorInstance("The GitHub login TokenExpires must be a date");

		auto *pApp = _LoginDetails.f_GetMember("App");
		if (!pApp)
			co_return fg_Move(Login);

		if (!pApp->f_IsObject())
			co_return DMibErrorInstance("The GitHub App login must be an object");

		if (auto UnrecognizedKey = fg_UnrecognizedKey(*pApp, {"AppID", "InstallationID", "Repository", "Owner", "PrivateKey", "PrivateKeyFile"}))
			co_return DMibErrorInstance("Unrecognized key '{}' in the GitHub App login"_f << *UnrecognizedKey);

		for (auto &Member : pApp->f_Object())
		{
			// GitHub shows App and installation IDs as numbers, so an integer ID is taken as its decimal digits.
			if (Member.f_Name() == "AppID" || Member.f_Name() == "InstallationID")
			{
				if (!Member.f_Value().f_IsString() && !Member.f_Value().f_IsInteger())
					co_return DMibErrorInstance("The GitHub App login {} must be a string or an integer"_f << Member.f_Name());
			}
			else if (!Member.f_Value().f_IsString())
				co_return DMibErrorInstance("The GitHub App login {} must be a string"_f << Member.f_Name());
		}

		CAppLogin AppLogin;
		if (auto *pAppID = pApp->f_GetMember("AppID"))
			AppLogin.m_AppID = pAppID->f_AsString();
		if (auto *pInstallationID = pApp->f_GetMember("InstallationID"))
			AppLogin.m_InstallationID = pInstallationID->f_AsString();
		AppLogin.m_Repository = pApp->f_GetMemberValue("Repository", "").f_String();
		AppLogin.m_Owner = pApp->f_GetMemberValue("Owner", "").f_String();

		if (AppLogin.m_AppID.f_IsEmpty())
			co_return DMibErrorInstance("The GitHub App login has no AppID");

		// An explicit InstallationID takes precedence, so only a repository lookup requires a valid Repository value. The check catches a
		// missing owner or name. A value of another form, such as a URL, fails at the installation lookup with an error that names it.
		if (AppLogin.m_Repository && AppLogin.m_InstallationID.f_IsEmpty())
		{
			auto iSlash = AppLogin.m_Repository.f_FindChar('/');
			if (iSlash <= 0 || iSlash == AppLogin.m_Repository.f_GetLen() - 1)
				co_return DMibErrorInstance("The GitHub App login's Repository '{}' isn't of the form owner/name"_f << AppLogin.m_Repository);
		}

		{
			CStr PrivateKey = pApp->f_GetMemberValue("PrivateKey", "").f_String();
			CStr PrivateKeyFile = pApp->f_GetMemberValue("PrivateKeyFile", "").f_String();

			if (!PrivateKey.f_IsEmpty() && !PrivateKeyFile.f_IsEmpty())
				co_return DMibErrorInstance("The GitHub App login has both PrivateKey and PrivateKeyFile");

			NContainer::CSecureByteVector PemPrivateKey;
			if (!PrivateKeyFile.f_IsEmpty())
				PemPrivateKey = co_await (fp_ReadAppPrivateKeyFile(PrivateKeyFile) % ("Could not read the GitHub App private key file '{}'"_f << PrivateKeyFile));
			else if (PrivateKey.f_IsEmpty())
				co_return DMibErrorInstance("The GitHub App login has no PrivateKey or PrivateKeyFile");
			else
				PemPrivateKey.f_Insert((uint8 const *)PrivateKey.f_GetStr(), PrivateKey.f_GetLen());

			auto CaptureScope = co_await (g_CaptureExceptions % "The GitHub App private key is not a valid unencrypted PEM private key");
			AppLogin.m_PrivateKey = NCryptography::CPublicCrypto::fs_ConvertToDer_PrivateKey(PemPrivateKey);
		}

		if (Login.m_Token)
		{
			if (auto *pExpires = _LoginDetails.f_GetMember("TokenExpires", EEJsonType_Date))
				AppLogin.m_TokenExpires = pExpires->f_Date();
			else
				Login.m_Token.f_Clear();
		}

		Login.m_AppLogin = fg_Move(AppLogin);

		co_return fg_Move(Login);
	}

	/// Overrides may suspend. f_Login keeps the current credentials until login preparation completes.
	TCFuture<CSecureByteVector> CGitHostingProvider_GitHub::fp_ReadAppPrivateKeyFile(CStr _Path)
	{
		auto BlockingActorCheckout = fg_BlockingActor();
		co_return co_await
			(
				g_Dispatch(BlockingActorCheckout) / [_Path]()
				{
					return NFile::CFile::fs_ReadFileSecure(_Path);
				}
			)
		;
	}

	DMibGitHostingProviderRegister(CGitHostingProvider_GitHub);
}
