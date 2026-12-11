// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Git/HostingProvider>

namespace NMib::NGit
{
	struct CGitNameFilter
	{
		CGitNameFilter() = default;
		CGitNameFilter
			(
				NEncoding::CEJsonSorted const &_Filters
				, NStr::CStr const &_IncludeKey
				, NStr::CStr const &_ExcludeKey
				, NStr::CStr const &_IncludeWildcardsKey
				, NStr::CStr const &_ExcludeWildcardsKey
			)
		;

		bool f_IsActive() const;
		bool f_Matches(NStr::CStr const &_Name) const;

		NContainer::TCVector<NStr::CStr> m_Exclude;
		NContainer::TCVector<NStr::CStr> m_Include;
		NContainer::TCVector<NStr::CStr> m_ExcludeWildcards;
		NContainer::TCVector<NStr::CStr> m_IncludeWildcards;
	};

	NStorage::TCOptional<NStr::CStr> fg_UnrecognizedKey(NEncoding::CEJsonSorted const &_Object, NContainer::TCSet<NStr::CStr> const &_Keys);
	NConcurrency::TCWrapped<void> fg_CheckConfigKeys(NEncoding::CEJsonSorted const &_Object, NContainer::TCSet<NStr::CStr> const &_Keys, NStr::CStr const &_Where);

	auto fg_CreateLoggedInGitHostingProvider(NStr::CStr _Provider, NEncoding::CEJsonSorted _Authentication, NStr::CStr _BaseDirectory)
		-> NConcurrency::TCFuture<NConcurrency::TCActor<CGitHostingProvider>>
	;
}

#ifndef DMibPNoShortCuts
using namespace NMib::NGit;
#endif
