// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProviderConfig.h"

#include <Mib/File/File>

namespace NMib::NGit
{
	/// Reads optional lists of exact names and wildcard patterns from the supplied config keys.
	CGitNameFilter::CGitNameFilter(CEJsonSorted const &_Filters, CStr const &_IncludeKey, CStr const &_ExcludeKey, CStr const &_IncludeWildcardsKey, CStr const &_ExcludeWildcardsKey)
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

	/// Returns whether a name must match an include rule. Exclusions can still apply when this returns false.
	bool CGitNameFilter::f_IsActive() const
	{
		return !m_Include.f_IsEmpty() || !m_IncludeWildcards.f_IsEmpty();
	}

	/// Matches the whole name. Exclusions take precedence, and an empty include filter allows any name.
	bool CGitNameFilter::f_Matches(CStr const &_Name) const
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

	/// Returns the name of the first member of `_Object` that isn't in `_Keys`. `_Object` must be a JSON object.
	TCOptional<CStr> fg_UnrecognizedKey(CEJsonSorted const &_Object, TCSet<CStr> const &_Keys)
	{
		for (auto &Member : _Object.f_Object())
		{
			if (!_Keys.f_FindEqual(Member.f_Name()))
				return Member.f_Name();
		}

		return {};
	}

	/// Requires a config object with only the allowed keys. Uses `_Where` to identify the object in errors.
	TCWrapped<void> fg_CheckConfigKeys(CEJsonSorted const &_Object, TCSet<CStr> const &_Keys, CStr const &_Where)
	{
		if (!_Object.f_IsObject())
			return DMibErrorInstance("{} must be an object"_f << _Where);

		if (auto UnrecognizedKey = fg_UnrecognizedKey(_Object, _Keys))
			return DMibErrorInstance("Unknown key '{}' in {}"_f << *UnrecognizedKey << _Where);

		return {};
	}

	/// Returns the provider actor after login. Resolves an App login's relative `PrivateKeyFile` against `_BaseDirectory`.
	auto fg_CreateLoggedInGitHostingProvider(CStr _Provider, CEJsonSorted _Authentication, CStr _BaseDirectory) -> TCFuture<TCActor<CGitHostingProvider>>
	{
		auto Providers = CGitHostingProvider::fs_EnumHostingProviders();
		auto *pClassName = Providers.f_FindEqual(_Provider);
		if (!pClassName)
			co_return DMibErrorInstance("Unknown Git hosting provider '{}'"_f << _Provider);

		if (auto *pApp = _Authentication.f_IsObject() ? _Authentication.f_GetMember("App", EEJsonType_Object) : nullptr)
		{
			if (auto *pPrivateKeyFile = pApp->f_GetMember("PrivateKeyFile", EEJsonType_String))
				*pPrivateKeyFile = CFile::fs_GetExpandedPath(pPrivateKeyFile->f_String(), _BaseDirectory);
		}

		auto HostingProvider = CGitHostingProvider::fs_CreateHostingProvider(*pClassName);

		co_await HostingProvider(&CGitHostingProvider::f_Login, fg_Move(_Authentication));

		co_return fg_Move(HostingProvider);
	}
}
