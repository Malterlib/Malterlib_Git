// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_Policy.h"

namespace NMib::NGit
{
	CGitPolicyActor::CGitPolicyActor() = default;
	CGitPolicyActor::~CGitPolicyActor() = default;

	/// Applies both rule sections before RemoveOther so their replacements are in place before deletion.
	/// Returns false for a skipped ruleset, or reports an error if the policy also requested deletion.
	auto CGitPolicyActor::f_ApplyPolicy_Rules(CApplyPolicyContext _BranchProtectionContext, CApplyPolicyContext _GenericRulesContext, CEJsonSorted _Policy) -> TCFuture<bool>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		auto fRemoveOther = [&](CStr const &_Section)
			{
				if (auto pRemoveOther = _Policy.f_GetMember("RemoveOther"))
					return pRemoveOther->f_GetMemberValue(_Section, false).f_Boolean();

				return false;
			}
		;

		bool bRemoveOtherBranchProtection = fRemoveOther("BranchProtection");
		bool bRemoveOtherGenericRules = fRemoveOther("GenericRules");

		// RemoveOther with an omitted section treats every existing rule in that section as unlisted.
		CEJsonSorted const NoRules(EJsonType_Object);
		auto pBranchProtection = _Policy.f_GetMember("BranchProtection");
		auto pGenericRules = _Policy.f_GetMember("GenericRules");

		// An empty section needs only the deletion pass, which can work even if rule details cannot be read.
		if (pBranchProtection && !(pBranchProtection->f_IsObject() && pBranchProtection->f_Object().f_IsEmpty()))
			co_await fp_ApplyPolicy_BranchProtection(_BranchProtectionContext, *pBranchProtection);

		bool bGenericRulesApplied = true;
		if (pGenericRules && !(pGenericRules->f_IsObject() && pGenericRules->f_Object().f_IsEmpty()))
			bGenericRulesApplied = co_await fp_ApplyPolicy_GenericRules(_GenericRulesContext, *pGenericRules);

		if ((bRemoveOtherGenericRules || bRemoveOtherBranchProtection) && !bGenericRulesApplied)
			co_return DMibErrorInstance("Nothing the policy doesn't list was deleted, since a generic ruleset it lists was left unchanged");

		if (bRemoveOtherGenericRules)
			co_await fp_RemoveOther_GenericRules(_GenericRulesContext, pGenericRules ? *pGenericRules : NoRules);

		if (bRemoveOtherBranchProtection)
			co_await fp_RemoveOther_BranchProtection(_BranchProtectionContext, pBranchProtection ? *pBranchProtection : NoRules);

		co_return bGenericRulesApplied;
	}
}
