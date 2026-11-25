// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProvider_GitHub.h"

#include <Mib/Cryptography/PublicCrypto>
#include <Mib/Encoding/JsonShortcuts>
#include <Mib/File/File>

namespace NMib::NGit
{
	/// _LoginDetails is {"Token": "..."} for a token GitHub issued to a user, or a GitHub App installation:
	/// {"App": {"AppID": "...", "PrivateKey": "<PEM>", "InstallationID": "..."}}, with "Repository": "owner/name" in place of
	/// "InstallationID" to look up the installation. Use "PrivateKeyFile" in place of "PrivateKey" to read the PEM from disk.
	/// To reuse an installation token until renewal is needed, pass "Token" and the date "TokenExpires".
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
		Login.m_Token = _LoginDetails.f_GetMemberValue("Token", "").f_String();

		auto *pApp = _LoginDetails.f_GetMember("App", EEJsonType_Object);
		if (!pApp)
			co_return fg_Move(Login);

		CAppLogin AppLogin;
		AppLogin.m_AppID = pApp->f_GetMemberValue("AppID", "").f_String();
		AppLogin.m_InstallationID = pApp->f_GetMemberValue("InstallationID", "").f_String();
		AppLogin.m_Repository = pApp->f_GetMemberValue("Repository", "").f_String();

		if (AppLogin.m_AppID.f_IsEmpty())
			co_return DMibErrorInstance("The GitHub App login has no AppID");

		if (AppLogin.m_InstallationID.f_IsEmpty() && AppLogin.m_Repository.f_IsEmpty())
			co_return DMibErrorInstance("The GitHub App login needs an InstallationID, or a Repository to find the installation from");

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
