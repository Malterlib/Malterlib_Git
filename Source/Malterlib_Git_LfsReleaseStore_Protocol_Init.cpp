// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_LfsReleaseStore.h"

namespace NMib::NGit
{
	TCFuture<void> CLfsReleaseStoreService::fp_Protocol_Init(CEJsonSorted const _Packet)
	{
		auto ExceptionCapture = co_await g_CaptureExceptions;

		mp_CurrentRemote = _Packet["event"].f_String();
		mp_CurrentOperation = _Packet["operation"].f_String();

		CStr Remote = _Packet["remote"].f_String();

		if (mp_bBorrowedHostingProvider && mp_CurrentOperation != "download")
			co_return DMibErrorInstance("This transfer agent supports downloads only");

		co_await fp_Init(Remote);

		co_await mp_pCommandLine->f_StdOut("{}\n");

		co_return {};
	}
}
