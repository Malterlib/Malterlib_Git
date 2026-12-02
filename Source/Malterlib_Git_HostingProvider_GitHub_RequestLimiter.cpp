// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProvider_GitHub.h"

namespace NMib::NGit
{
	CGitHubRequestLimiter::CGitHubRequestLimiter(umint _MaxConcurrent, uint32 _MaxPoints, fp64 _WindowSeconds)
		: mp_Sequencer("GitHub requests", _MaxConcurrent)
		, mp_WindowSeconds(_WindowSeconds)
		, mp_MaxPoints(_MaxPoints)
	{
	}

	CGitHubRequestLimiter::~CGitHubRequestLimiter() = default;

	// GitHub's secondary rate limits count the requests of a client together, so every GitHub provider of a concurrency manager,
	// such as the one per repository when mib applies policies, shares one limiter
	TCWrapped<TCActor<CGitHubRequestLimiter>> CGitHubRequestLimiter::fs_GetShared(CConcurrencyManager &_Manager)
	{
		return _Manager.f_GetSingleton<CGitHubRequestLimiter>
			(
				[&_Manager]
				{
					return _Manager.f_ConstructActor(fg_Construct<CGitHubRequestLimiter>());
				}
			)
		;
	}

	// Monotonic, so that a change of the system clock moves neither a pause nor the window
	fp64 CGitHubRequestLimiter::fsp_Now()
	{
		return fp64(NTime::CSystem_Time::fs_GetTimerValue()) * NTime::CSystem_Time::fs_TimerFrequencyReciprocal();
	}

	/// Returns 0 when a request that costs _Points can start: when no rate limit is being waited out, and the points of the
	/// requests started in the last window leave room for it, or none were started. Otherwise returns how long to wait first.
	fp64 CGitHubRequestLimiter::fp_WaitSeconds(uint32 _Points)
	{
		fp64 Now = fsp_Now();
		if (Now < mp_PausedUntil)
			return mp_PausedUntil - Now;

		umint nExpired = 0;
		for (auto &Spent : mp_Spent)
		{
			if (Now - Spent.m_Time < mp_WindowSeconds)
				break;

			mp_nSpentPoints -= Spent.m_Points;
			++nExpired;
		}

		if (nExpired)
			mp_Spent.f_Remove(0, nExpired);

		if (mp_nSpentPoints == 0 || mp_nSpentPoints + _Points <= mp_MaxPoints)
			return 0.0;

		return mp_WindowSeconds - (Now - mp_Spent[0].m_Time);
	}

	/// Returns once a request that costs _Points may be sent, which it may until the returned subscription is destroyed, or
	/// returns no subscription and charges nothing when that is later than _NotAfter, when it is valid. Waits without holding a
	/// slot, so that a request waiting out a limit doesn't keep the limiter from being destroyed.
	TCFuture<CActorSubscription> CGitHubRequestLimiter::f_Acquire(uint32 _Points, NTime::CTime _NotAfter)
	{
		auto CheckDestroy = co_await f_CheckDestroyedOnResume();

		while (true)
		{
			if (fp64 WaitSeconds = fp_WaitSeconds(_Points); WaitSeconds > 0.0)
			{
				co_await fg_Timeout(fg_Max(WaitSeconds, mcp_MinWaitSeconds));
				continue;
			}

			auto Slot = co_await mp_Sequencer.f_Sequence();

			// Another request can have used the room, or a rate limit paused requests, while this one waited for a slot
			if (fp_WaitSeconds(_Points) > 0.0)
				continue;

			if (_NotAfter.f_IsValid() && _NotAfter < NTime::CTime::fs_NowUTC())
				co_return nullptr;

			mp_Spent.f_Insert(CSpent{.m_Time = fsp_Now(), .m_Points = _Points});
			mp_nSpentPoints += _Points;

			co_return fg_Move(Slot);
		}
	}

	TCFuture<void> CGitHubRequestLimiter::f_Pause(fp64 _Seconds)
	{
		mp_PausedUntil = fg_Max(mp_PausedUntil, fsp_Now() + _Seconds);

		co_return {};
	}

	TCFuture<void> CGitHubRequestLimiter::fp_Destroy()
	{
		co_await fg_Move(mp_Sequencer).f_Destroy();

		co_return {};
	}
}
