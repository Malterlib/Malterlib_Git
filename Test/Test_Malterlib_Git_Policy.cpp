// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Git/Policy>
#include <Mib/Test/Exception>

namespace
{
	using namespace NMib;
	using namespace NMib::NEncoding;
	using namespace NMib::NGit;
	using namespace NMib::NStr;
	using namespace NMib::NTest;

	struct CPolicy_Tests : CTest
	{
		void f_DoTests();
	};

	void CPolicy_Tests::f_DoTests()
	{
		DMibTestSuite("Resolve")
		{
			auto fResolve = [](CStr const &_Fragments, CStr const &_Policy)
				{
					return fg_ResolveRepositoryPolicy(CEJsonSorted::fs_FromString(_Fragments), CEJsonSorted::fs_FromString(_Policy)).f_ToString();
				}
			;

			auto fExpected = [](CStr const &_Policy)
				{
					return CEJsonSorted::fs_FromString(_Policy).f_ToString();
				}
			;

			DMibTestCategory("Merge")
			{
				CStr Fragments = R"-----(
					{
						"Base": {
							"Permissions": {"Teams": {"coders": "write", "pushers": "maintain"}, "RemoveOther": true}
							, "GenericRules": {
								"Linear history": {"Target": "Branch", "IncludeRefNames": ["~ALL"], "Rules": [{"Type": "LinearHistory"}]}
								, "master": {"Target": "Branch", "IncludeRefNames": ["refs/heads/master"], "Rules": [{"Type": "Deletion"}]}
							}
							, "RepositorySettings": {"HasWiki": false, "CustomProperties": {"Kind": "Library"}}
						}
						, "Release store": {
							"Permissions": {"Users": {"kdahlp4": "read"}}
							, "GenericRules": {
								"master": {"Target": "Branch", "IncludeRefNames": ["refs/heads/master"], "Rules": [{"Type": "FastForwardOnly"}]}
								, "LFS NoDelete": {"Target": "Tag", "IncludeRefNames": ["refs/tags/lfs/*"], "Rules": [{"Type": "Deletion"}]}
							}
						}
					}
				)-----";

				CStr Policy = R"-----(
					{
						"Fragments": ["Base", "Release store"]
						, "Permissions": {"Teams": {"coders": null}}
						, "GenericRules": {"Linear history": null}
						, "RepositorySettings": {"CustomProperties": {"Kind": null}}
						, "RemoveOther": {"BranchProtection": true}
					}
				)-----";

				CStr Expected = R"-----(
					{
						"Permissions": {"Teams": {"pushers": "maintain"}, "Users": {"kdahlp4": "read"}, "RemoveOther": true}
						, "GenericRules": {
							"master": {"Target": "Branch", "IncludeRefNames": ["refs/heads/master"], "Rules": [{"Type": "FastForwardOnly"}]}
							, "LFS NoDelete": {"Target": "Tag", "IncludeRefNames": ["refs/tags/lfs/*"], "Rules": [{"Type": "Deletion"}]}
						}
						, "RepositorySettings": {"HasWiki": false, "CustomProperties": {"Kind": null}}
						, "RemoveOther": {"BranchProtection": true}
					}
				)-----";

				DMibExpect(fResolve(Fragments, Policy), ==, fExpected(Expected));
			};

			DMibTestCategory("NestedFragments")
			{
				CStr Fragments = R"-----(
					{
						"Teams": {"Permissions": {"Teams": {"coders": "write", "reviewers": "read"}}}
						, "Malterlib": {"Fragments": ["Teams"], "Permissions": {"Teams": {"coders": "maintain"}}}
					}
				)-----";

				CStr Policy = R"-----({"Fragments": ["Malterlib"], "Permissions": {"Teams": {"reviewers": "write"}}})-----";
				CStr Expected = R"-----({"Permissions": {"Teams": {"coders": "maintain", "reviewers": "write"}}})-----";

				DMibExpect(fResolve(Fragments, Policy), ==, fExpected(Expected));
			};

			DMibTestCategory("NoFragments")
			{
				CStr Policy = R"-----({"ActionsSettings": {"ActionsEnabled": false}})-----";

				DMibExpect(fResolve("{}", Policy), ==, fExpected(Policy));
				DMibExpect(fg_ResolveRepositoryPolicy(CEJsonSorted(), CEJsonSorted::fs_FromString(Policy)).f_ToString(), ==, fExpected(Policy));
			};

			DMibTestCategory("DefaultOperator")
			{
				CStr Policy = R"-----({"GenericRules": {"master": {"Rules": [{"Type": "CommitMessage", "Pattern": "ABC-"}]}}})-----";

				DMibExpect(fResolve("{}", Policy), ==, fExpected(Policy));
			};

			DMibTestCategory("Errors")
			{
				DMibExpectException(fResolve("{}", R"-----({"Fragments": ["Missing"]})-----"), DMibErrorInstance("Unknown policy fragment 'Missing'"));

				DMibExpectException
					(
						fResolve(R"-----({"A": {"Fragments": ["B"]}, "B": {"Fragments": ["A"]}})-----", R"-----({"Fragments": ["A"]})-----")
						, DMibErrorInstance("Policy fragment 'A' includes itself: A -> B -> A")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Ruless": []}}})-----")
						, DMibErrorInstance("Unrecognized key 'Ruless' in 'GenericRules.master' of the policy")
					)
				;

				DMibExpectException
					(
						fResolve(R"-----({"A": {"BranchProtections": {}}})-----", R"-----({"Fragments": ["A"]})-----")
						, DMibErrorInstance("Unrecognized key 'BranchProtections' in policy fragment 'A'")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "PullRequest", "RequiredApprovingReviewCount": "1"}]}}})-----")
						, DMibErrorInstance("'GenericRules.master.Rules[0].RequiredApprovingReviewCount' of the policy must be an integer from 0 to 255")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "PullRequest", "RequiredApprovingReviewCount": -1}]}}})-----")
						, DMibErrorInstance("'GenericRules.master.Rules[0].RequiredApprovingReviewCount' of the policy must be an integer from 0 to 255")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"BranchProtection": {"master": {"RequiredApprovingReviewCount": -1}}})-----")
						, DMibErrorInstance("'BranchProtection.master.RequiredApprovingReviewCount' of the policy must be an integer from 0 to 4294967295")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "PullRequest", "AllowFetchAndMerge": true}]}}})-----")
						, DMibErrorInstance("Unrecognized key 'AllowFetchAndMerge' in 'GenericRules.master.Rules[0]' of the policy")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "MergeQueue"}]}}})-----")
						, DMibErrorInstance("Unknown Type 'MergeQueue' in 'GenericRules.master.Rules[0]' of the policy")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"BypassActors": [{"Actor": {"Type": "Team"}, "Mode": "Always"}]}}})-----")
						, DMibErrorInstance("'GenericRules.master.BypassActors[0].Actor' of the policy has no 'Value'")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Target": null}}})-----")
						, DMibErrorInstance("'GenericRules.master.Target' of the policy must be one of: Branch, Tag")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "Workflow", "Workflows": [{"Path": "ci.yml"}]}]}}})-----")
						, DMibErrorInstance("'GenericRules.master.Rules[0].Workflows[0]' of the policy has no 'WorkflowRepository'")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"master": {"Rules": [{"Type": "BranchName", "Operator": "StartsWith"}]}}})-----")
						, DMibErrorInstance("'GenericRules.master.Rules[0]' of the policy has no 'Pattern'")
					)
				;

				DMibExpectException
					(
						fResolve("{}", R"-----({"GenericRules": {"": {"Target": "Branch"}}})-----")
						, DMibErrorInstance("'GenericRules' of the policy has an entry with an empty name")
					)
				;

				DMibExpectException(fResolve("{}", R"-----({"GenericRules": null})-----"), DMibErrorInstance("'GenericRules' of the policy must be an object"));
			};
		};

		DMibTestSuite("ValidateFragments")
		{
			DMibExpectNoException(fg_ValidateRepositoryPolicyFragments(CEJsonSorted::fs_FromString(R"-----({"A": {"Fragments": ["B"]}, "B": {}})-----")));
			DMibExpectNoException(fg_ValidateRepositoryPolicyFragments(CEJsonSorted()));

			DMibExpectException
				(
					fg_ValidateRepositoryPolicyFragments(CEJsonSorted::fs_FromString(R"-----({"Unused": {"Permissions": {"Team": {}}}})-----"))
					, DMibErrorInstance("Unrecognized key 'Team' in 'Permissions' of policy fragment 'Unused'")
				)
			;

			DMibExpectException
				(
					fg_ValidateRepositoryPolicyFragments(CEJsonSorted::fs_FromString(R"-----(["A"])-----"))
					, DMibErrorInstance("The policy fragments must be an object of fragments by name")
				)
			;
		};
	}
}

DMibTestRegister(CPolicy_Tests, Malterlib::Git);
