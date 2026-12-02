// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "Malterlib_Git_HostingProvider_GitHub.h"

#include <Mib/Web/HttpClient>

namespace NMib::NGit
{
	TCMap<CStr, CStr> CGitHostingProvider_GitHub::fsp_GetPublicRestHeaders()
	{
		return
			{
				{"Accept", "application/vnd.github+json"}
				, {"User-Agent", "MalterlibGitHostingProvider"}
				, {"X-GitHub-Api-Version", "2022-11-28"}
			}
		;
	}

	TCFuture<TCMap<CStr, CStr>> CGitHostingProvider_GitHub::fp_GetRestHeaders()
	{
		auto AccessToken = co_await fp_EnsureAccessToken();

		TCMap<CStr, CStr> Headers = fsp_GetPublicRestHeaders();
		if (AccessToken.m_Token)
			Headers["Authorization"] = "Bearer {}"_f << AccessToken.m_Token;

		co_return fg_Move(Headers);
	}

	CStr const *CGitHostingProvider_GitHub::CFieldTranslations::f_GetMalterlibField(CStr const &_GitHubField) const
	{
		auto iField = fg_BinarySearch(m_pFields, m_nFields, _GitHubField);
		if (iField >= 0)
			return &m_pFields[iField].m_MalterlibField;

		return nullptr;
	}

	CExceptionPointer CGitHostingProvider_GitHub::fp_GetRestError(CStr const &_Description, CHttpClientActor::CResult const &_Result, CFieldTranslations const &_FieldTranslation)
	{
		CStr Error = _Result.m_Body;

		CGitHostingProviderExceptionData ExceptionData;
		static_cast<CHttpClientRequestExceptionData &>(ExceptionData) = CHttpClientRequestExceptionData::fs_FromResult(_Result);
		ExceptionData.m_GitRawError = _Result.m_Body;

		try
		{
			CJsonSorted ErrorJson = CJsonSorted::fs_FromString(Error);
			if (auto pMember = ErrorJson.f_GetMember("message", EJsonType_String))
				Error = pMember->f_String();

			if (auto pErrors = ErrorJson.f_GetMember("errors", EJsonType_Array))
			{
				for (auto &ErrorJson : pErrors->f_Array())
				{
					if (ErrorJson.f_IsString())
					{
						fg_AddStrSep(Error, ErrorJson.f_String(), ". ");
						continue;
					}

					auto &GitError = ExceptionData.m_GitErrors.f_Insert();

					if (auto Resource = ErrorJson.f_GetMemberValue("resource", CStr()).f_String())
					{
						fg_AddStrSep(Error, "Resource: {}"_f << Resource, ". ");
						GitError.m_Resource = Resource;
					}

					if (auto Field = ErrorJson.f_GetMemberValue("field", CStr()).f_String())
					{
						fg_AddStrSep(Error, "Field: {}"_f << Field, ". ");
						if (auto *pField = _FieldTranslation.f_GetMalterlibField(Field))
							GitError.m_Field = *pField;
						else
							GitError.m_Field = Field;
					}

					if (auto Code = ErrorJson.f_GetMemberValue("code", CStr()).f_String())
					{
						fg_AddStrSep(Error, "Code: {}"_f << Code, ". ");
						if (Code == "missing")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_ResourceDoesNotExist;
						else if (Code == "already_exists")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_ResourceAlreadyExists;
						else if (Code == "missing_field")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_MissingRequiredParameter;
						else if (Code == "invalid")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_InvalidParameter;
						else if (Code == "unprocessable")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_ParametersInvalid;
						else if (Code == "custom")
							GitError.m_Code = EGitHostingProviderErrorCode::mc_Custom;
					}

					if (auto Message = ErrorJson.f_GetMemberValue("message", CStr()).f_String())
					{
						fg_AddStrSep(Error, "Message: {}"_f << Message, ". ");
						GitError.m_Message = Message;
					}
				}
			}
		}
		catch (...)
		{
		}

		if (auto RateLimit = fs_GetRateLimit(_Result.m_StatusCode, _Result.m_Headers, _Result.m_Body, NTime::CTime::fs_NowUTC()))
		{
			if (RateLimit->m_ResetTime.f_IsValid())
				fg_AddStrSep(Error, "Rate limited until {} UTC"_f << RateLimit->m_ResetTime, ". ");
			else
				fg_AddStrSep(Error, "Rate limited", ". ");

			ExceptionData.m_RateLimit = fg_Move(*RateLimit);
		}

		return DMibErrorInstanceGitHostingProvider("{} failed with status {} ({}): {}"_f << _Description << _Result.m_StatusCode << _Result.m_StatusMessage << Error, fg_Move(ExceptionData));
	}

	// Primary limits answer with X-RateLimit-Remaining 0 and the reset as Unix seconds in X-RateLimit-Reset. Secondary limits
	// answer with Retry-After in seconds, which takes precedence, or with neither and a message naming the secondary rate limit,
	// after which GitHub says to wait at least a minute. Any other 403 is a permission error, not a rate limit.
	auto CGitHostingProvider_GitHub::fs_GetRateLimit(uint32 _StatusCode, TCMap<CStr, CStr, CCompareNoCase> const &_Headers, CStr const &_Body, NTime::CTime const &_Now)
		-> TCOptional<CGitHostingProviderRateLimit>
	{
		if (_StatusCode != 403 && _StatusCode != 429)
			return {};

		auto fGetHeader = [&](CStr const &_Name) -> TCOptional<uint64>
			{
				auto *pValue = _Headers.f_FindEqual(_Name);
				if (!pValue)
					return {};

				int64 Value = pValue->f_Trim().f_ToInt(int64(-1));
				if (Value < 0)
					return {};

				return uint64(Value);
			}
		;

		CGitHostingProviderRateLimit RateLimit;
		RateLimit.m_Remaining = fGetHeader("X-RateLimit-Remaining");
		RateLimit.m_RetryAfterSeconds = fGetHeader("Retry-After");
		auto ResetUnixSeconds = fGetHeader("X-RateLimit-Reset");

		bool bPrimaryLimitExceeded = RateLimit.m_Remaining && *RateLimit.m_Remaining == 0;
		bool bSecondaryLimitMessage = _Body.f_FindNoCase("secondary rate limit") >= 0;

		if (_StatusCode != 429 && !RateLimit.m_RetryAfterSeconds && !bPrimaryLimitExceeded && !bSecondaryLimitMessage)
			return {};

		if (!RateLimit.m_RetryAfterSeconds && !bPrimaryLimitExceeded && bSecondaryLimitMessage)
			RateLimit.m_RetryAfterSeconds = 60;

		if (RateLimit.m_RetryAfterSeconds)
			RateLimit.m_ResetTime = _Now + NTime::CTimeSpanConvert::fs_CreateSecondSpan(int64(*RateLimit.m_RetryAfterSeconds));
		else if (ResetUnixSeconds && bPrimaryLimitExceeded)
			RateLimit.m_ResetTime = NTime::CTimeConvert::fs_FromUnixSeconds(*ResetUnixSeconds);

		return RateLimit;
	}

	// GraphQL answers a rate limit with 200 and an error in its errors: one of the type RATE_LIMITED for a primary limit, or
	// one whose message names a secondary rate limit. The headers then tell the reset as for REST.
	auto CGitHostingProvider_GitHub::fs_GetGraphQlRateLimit(TCMap<CStr, CStr, CCompareNoCase> const &_Headers, CStr const &_Body, NTime::CTime const &_Now)
		-> TCOptional<CGitHostingProviderRateLimit>
	{
		CJsonSorted Json;
		try
		{
			Json = CJsonSorted::fs_FromString(_Body);
		}
		catch (NException::CException const &)
		{
			return {};
		}

		auto *pErrors = Json.f_IsObject() ? Json.f_GetMember("errors", EJsonType_Array) : nullptr;
		if (!pErrors)
			return {};

		for (auto &Error : pErrors->f_Array())
		{
			if (!Error.f_IsObject())
				continue;

			CStr Message = Error.f_GetMemberValue("message", CStr()).f_String();
			if (Error.f_GetMemberValue("type", CStr()).f_String() == "RATE_LIMITED" || Message.f_FindNoCase("secondary rate limit") >= 0)
				return fs_GetRateLimit(429, _Headers, Message, _Now);
		}

		return {};
	}

	CStr CGitHostingProvider_GitHub::fs_GetNextPageUrl(CStr const &_LinkHeader)
	{
		CStr Rel;
		aint nParsed = 0;
		ch8 const *pParse = _LinkHeader;
		while (*pParse)
		{
			CStr NextPage;

			pParse = (CStr::CParse("<{}>; rel=\"{}\"") >> NextPage >> Rel).f_ByPointer().f_Parse(pParse, nParsed);

			if (nParsed != 2)
				break;

			if (NextPage.f_StartsWith("https://api.github.com/") && Rel == "next")
				return NextPage;

			if (*pParse == ',')
				++pParse;
			fg_ParseWhiteSpace(pParse);

			if (*pParse != '<')
				break;
		}

		return {};
	}

	// Appends the items of _Page to o_Result. Without _PagedArrayMember both are arrays; with it both are objects whose
	// _PagedArrayMember holds the items, and the other members of the first page are kept. Returns true once o_Result holds
	// _MaxItems items, truncating it to that count; 0 means no limit.
	bool CGitHostingProvider_GitHub::fs_MergeRestPage(CJsonSorted &o_Result, CJsonSorted &&_Page, CStr const &_PagedArrayMember, umint _MaxItems)
	{
		auto fGetItems = [&](CJsonSorted &_Json, ch8 const *_pWhich) -> CJsonSorted::CArray &
			{
				if (!_PagedArrayMember)
				{
					if (!_Json.f_IsArray())
					{
						DMibError
							(
								"Unexpected paged GitHub request where {} result wasn't an array. Type: {}."_f
								<< _pWhich
								<< fg_EJsonTypeToString((EEJsonType)_Json.f_Type()) // EJsonType is a subset of EEJsonType
							)
						;
					}

					return _Json.f_Array();
				}

				if (auto *pItems = _Json.f_GetMember(_PagedArrayMember, EJsonType_Array))
					return pItems->f_Array();

				DMibError("Unexpected paged GitHub request where {} result has no '{}' array"_f << _pWhich << _PagedArrayMember);
			}
		;

		if (!o_Result.f_IsValid())
			o_Result = fg_Move(_Page);
		else
			fGetItems(o_Result, "previous").f_Insert(fg_Move(fGetItems(_Page, "new")));

		if (!_MaxItems)
			return false;

		auto &Items = fGetItems(o_Result, "merged");
		if (Items.f_GetLen() < _MaxItems)
			return false;

		Items.f_SetLen(_MaxItems);

		return true;
	}

	TCMap<CStr, CStr> CGitHostingProvider_GitHub::fsp_WithAuthorization(TCMap<CStr, CStr> const &_Headers, CStr const &_Authorization)
	{
		TCMap<CStr, CStr> Headers = _Headers;
		if (_Authorization)
			Headers["Authorization"] = _Authorization;

		return Headers;
	}

	/// Returns how long to wait before sending again a request whose answer is _Result, or nothing when the answer isn't a rate
	/// limit, or the limit resets more than mcp_MaxRateLimitWaitSeconds later. The reset is a time on GitHub's clock, so the
	/// wait is measured from the Date of the answer, not on this clock. GitHub gives the reset in whole seconds and can still
	/// refuse at it, so a margin that doubles with each attempt is added.
	TCOptional<fp64> CGitHostingProvider_GitHub::fsp_RateLimitWaitSeconds(CHttpClientActor::CResult const &_Result, umint _iAttempt, ERequestApi _Api)
	{
		auto ServerNow = NTime::CTime::fs_NowUTC();
		if (auto *pDate = _Result.m_Headers.f_FindEqual("Date"))
		{
			if (auto ServerDate = fs_ParseHttpDate(*pDate); ServerDate.f_IsValid())
				ServerNow = ServerDate;
		}

		auto RateLimit
			= _Api == ERequestApi::mc_GraphQl && _Result.m_StatusCode == 200
			? fs_GetGraphQlRateLimit(_Result.m_Headers, _Result.m_Body, ServerNow)
			: fs_GetRateLimit(_Result.m_StatusCode, _Result.m_Headers, _Result.m_Body, ServerNow)
		;
		if (!RateLimit)
			return {};

		// A rate limit that doesn't tell its reset is waited out for a minute, as GitHub asks for secondary limits
		fp64 ResetSeconds = 60.0;
		if (RateLimit->m_ResetTime.f_IsValid())
			ResetSeconds = fg_Max((RateLimit->m_ResetTime - ServerNow).f_GetSecondsFraction(), 0.0);

		if (ResetSeconds > mcp_MaxRateLimitWaitSeconds)
			return {};

		return ResetSeconds + mcp_RateLimitResetMarginSeconds * fp64(uint64(1) << (_iAttempt - 1));
	}

	/// Sends the request that _fSend makes, which costs _Points of GitHub's secondary rate limit, while it holds a slot of the
	/// GitHub request limiter of its concurrency manager. An answer that a rate limit refused pauses every request of the limiter,
	/// before the slot is released, and is sent again after the pause, for at most mcp_MaxAttempts attempts. Other
	/// answers, and that of the last attempt, are returned as they are. An idempotent request whose connection failed, as when
	/// GitHub closes it without an answer, is sent again after a short wait, for at most mcp_MaxConnectionAttempts attempts. A
	/// request is sent at most mcp_MaxAttempts times in all.
	/// _fSend is called once per attempt and has to make the whole request each time, with the Authorization header it is
	/// given, which is fresh for each attempt. A request that waited while the provider logged in again fails instead of being
	/// sent with the other login.
	auto CGitHostingProvider_GitHub::fp_Request(uint32 _Points, ERequestAuthorization _Authorization, ERequestApi _Api, ERequestIdempotency _Idempotency, FSendRequest _fSend)
		-> TCFuture<CHttpClientActor::CResult>
	{
		co_await ECoroutineFlag_CaptureExceptions;

		auto Limiter = co_await CGitHubRequestLimiter::fs_GetShared(f_ConcurrencyManager());
		uint64 LoginGeneration = mp_LoginGeneration;

		umint iConnectionAttempt = 1;
		umint nSends = 0;
		for (umint iAttempt = 1;;)
		{
			// Renewing is a request of its own, so it happens before this one takes a slot
			NTime::CTime TokenNotAfter;
			if (_Authorization == ERequestAuthorization::mc_AccessToken)
			{
				if (mp_LoginGeneration != LoginGeneration)
					co_return DMibErrorInstance("The GitHub login changed while the request waited to be sent");

				co_await fp_EnsureAccessToken();

				if (mp_AppLogin && mp_AppLogin->m_TokenExpires.f_IsValid())
					TokenNotAfter = mp_AppLogin->m_TokenExpires - NTime::CTimeSpanConvert::fs_CreateSpanFromSeconds(mcp_TokenSendMarginSeconds);

				// A token that looks too old right after renewing, as with a skewed clock, is sent as it is instead of renewed again
				if (TokenNotAfter.f_IsValid() && TokenNotAfter < NTime::CTime::fs_NowUTC())
					TokenNotAfter = {};
			}

			CHttpClientActor::CResult Result;
			bool bRetry = false;
			bool bConnectionFailed = false;
			{
				auto Slot = co_await Limiter(&CGitHubRequestLimiter::f_Acquire, _Points, TokenNotAfter);

				// The token got too old while the request waited for a slot: renew it and wait again
				if (!Slot)
					continue;

				if (mp_LoginGeneration != LoginGeneration)
					co_return DMibErrorInstance("The GitHub login changed while the request waited to be sent");

				CStr Authorization;
				if (_Authorization == ERequestAuthorization::mc_AccessToken && mp_Token)
					Authorization = "Bearer {}"_f << mp_Token;

				auto SendResult = co_await _fSend(Authorization).f_Wrap();
				++nSends;

				if (!SendResult)
				{
					if (_Idempotency != ERequestIdempotency::mc_Idempotent || iConnectionAttempt >= mcp_MaxConnectionAttempts || nSends >= mcp_MaxAttempts)
						co_return SendResult.f_GetException();

					bConnectionFailed = true;
				}
				else
				{
					Result = fg_Move(*SendResult);

					if (auto WaitSeconds = fsp_RateLimitWaitSeconds(Result, iAttempt, _Api))
					{
						co_await Limiter(&CGitHubRequestLimiter::f_Pause, *WaitSeconds);
						bRetry = nSends < mcp_MaxAttempts;
					}
				}
			}

			// Waits without holding the slot
			if (bConnectionFailed)
			{
				co_await fg_Timeout(mcp_ConnectionRetrySeconds * fp64(uint64(1) << (iConnectionAttempt - 1)));
				++iConnectionAttempt;
				continue;
			}

			if (!bRetry)
				co_return fg_Move(Result);

			++iAttempt;
		}
	}

	auto CGitHostingProvider_GitHub::fp_RestApi
		(
			CStr _Path
			, CStr _ErrorDescription
			, TCMap<CStr, CStr> _QueryParams
			, uint32 _EmptyStatus
			, uint32 _ExpectedStatus
			, CStr _PagedArrayMember
			, umint _MaxItems
		)
		-> TCFuture<CJsonSorted>
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		CJsonSorted ReturnJson;

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		TCVector<NWeb::NHTTP::CUrl::CQueryEntry> QueryEntries;

		if (!_QueryParams.f_FindEqual("per_page"))
		{
			umint PerPage = 100;
			if (_MaxItems && _MaxItems < PerPage)
				PerPage = _MaxItems;

			QueryEntries.f_Insert({"per_page", CStr::fs_ToStr(PerPage)});
		}

		for (auto &Value : _QueryParams)
			QueryEntries.f_Insert({_QueryParams.fs_GetKey(Value), Value});

		Url.f_SetQuery(QueryEntries);

		CStr PageUrl = Url.f_Encode();

		// All pages must use credentials from one login. fp_Request can suspend before it takes the login it sends with. A renewed token sees
		// the same repositories, since a token reused at login must be an unrestricted token of the login's installation.
		uint64 const LoginGeneration = mp_LoginGeneration;
		auto fLoginChangedError = [&]() -> CExceptionPointer
			{
				if (mp_LoginGeneration == LoginGeneration)
					return {};

				return DMibErrorInstance("{}: The GitHub login changed while the result was being requested"_f << _ErrorDescription);
			}
		;

		while (PageUrl)
		{
			// fp_Request renews the token of the current login, which would be a replacement login once the login changed between pages.
			if (auto pError = fLoginChangedError())
				co_return fg_Move(pError);

			auto Result = co_await fp_Request
				(
					CGitHubRequestLimiter::mc_ReadPoints
					, ERequestAuthorization::mc_AccessToken
					, ERequestApi::mc_Rest
					, ERequestIdempotency::mc_Idempotent
					, [this, PageUrl](CStr const &_Authorization)
					{
						return mp_HttpClientActor(&CHttpClientActor::f_Get, PageUrl, fsp_WithAuthorization(fsp_GetPublicRestHeaders(), _Authorization)).f_Call();
					}
				)
			;

			// A response that arrives after a later login is returned, since fp_Request sent it with the login the read started under.
			// Callers that need a result of the current login check the login after the call.
			PageUrl.f_Clear();

			if (Result.m_StatusCode == _EmptyStatus)
				co_return {};

			if (Result.m_StatusCode != _ExpectedStatus)
				co_return fp_GetRestError("{}: GitHub request"_f << _ErrorDescription, Result, {});

			{
				auto CaptureScope = co_await g_CaptureExceptions;

				if (fs_MergeRestPage(ReturnJson, CJsonSorted::fs_FromString(Result.m_Body), _PagedArrayMember, _MaxItems))
					break;

				if (auto *pLink = Result.m_Headers.f_FindEqual("link"))
					PageUrl = fs_GetNextPageUrl(*pLink);
			}
		}

		co_return fg_Move(ReturnJson);
	}

	auto CGitHostingProvider_GitHub::fp_RestApiPut(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, TCSet<uint32> _ExpectedStatuses)
		-> TCFuture<void>
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		auto Result = co_await fp_Request
			(
				CGitHubRequestLimiter::mc_WritePoints
				, ERequestAuthorization::mc_AccessToken
				, ERequestApi::mc_Rest
				, ERequestIdempotency::mc_Idempotent
				, [this, EncodedUrl = Url.f_Encode(), _Value](CStr const &_Authorization)
				{
					return mp_HttpClientActor(&CHttpClientActor::f_Put, EncodedUrl, fsp_WithAuthorization(fsp_GetPublicRestHeaders(), _Authorization), _Value).f_Call();
				}
			)
		;

		if (!_ExpectedStatuses.f_Exists(Result.m_StatusCode))
			co_return fp_GetRestError("{}: GitHub put request"_f << _ErrorDescription, Result, _FieldTranslation);

		co_return {};
	}

	TCFuture<CJsonSorted> CGitHostingProvider_GitHub::fp_RestApiPost(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, uint32 _ExpectedStatus)
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		auto Result = co_await fp_Request
			(
				CGitHubRequestLimiter::mc_WritePoints
				, ERequestAuthorization::mc_AccessToken
				, ERequestApi::mc_Rest
				, ERequestIdempotency::mc_NotIdempotent
				, [this, EncodedUrl = Url.f_Encode(), _Value](CStr const &_Authorization)
				{
					return mp_HttpClientActor(&CHttpClientActor::f_Post, EncodedUrl, fsp_WithAuthorization(fsp_GetPublicRestHeaders(), _Authorization), _Value).f_Call();
				}
			)
		;

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub post request"_f << _ErrorDescription, Result, _FieldTranslation);

		auto CaptureScope = co_await g_CaptureExceptions;

		co_return CJsonSorted::fs_FromString(Result.m_Body);
	}

	TCFuture<CJsonSorted> CGitHostingProvider_GitHub::fp_RestApiPatch(CStr _Path, CJsonSorted _Value, CStr _ErrorDescription, CFieldTranslations _FieldTranslation, uint32 _ExpectedStatus)
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		auto Result = co_await fp_Request
			(
				CGitHubRequestLimiter::mc_WritePoints
				, ERequestAuthorization::mc_AccessToken
				, ERequestApi::mc_Rest
				, ERequestIdempotency::mc_NotIdempotent
				, [this, EncodedUrl = Url.f_Encode(), _Value](CStr const &_Authorization)
				{
					return mp_HttpClientActor(&CHttpClientActor::f_Patch, EncodedUrl, fsp_WithAuthorization(fsp_GetPublicRestHeaders(), _Authorization), _Value).f_Call();
				}
			)
		;

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub patch request"_f << _ErrorDescription, Result, _FieldTranslation);

		auto CaptureScope = co_await g_CaptureExceptions;

		co_return CJsonSorted::fs_FromString(Result.m_Body);
	}

	auto CGitHostingProvider_GitHub::fp_RestApiUploadFile
		(
			CStr _Path
			, TCActorFunctor<TCFuture<CByteVector> (umint _nBytes)> _fReadData
			, uint64 _DataSize
			, CStr _ErrorDescription
			, uint32 _ExpectedStatus
		)
		-> TCFuture<CJsonSorted>
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://uploads.github.com/{}"_f << _Path);

		CHttpClientActor::CRequest Request;

		Request.m_URL = Url.f_Encode();
		Request.m_Method = CHttpClientActor::EMethod_POST;
		Request.m_Headers = co_await fp_GetRestHeaders();
		Request.m_Headers["Content-Type"] = "application/octet-stream";

		auto &SendData = Request.f_AsyncSend();
		SendData.m_Size = _DataSize;
		SendData.m_fRead = fg_Move(_fReadData);

		// Streamed, so not through fp_Request, which can send a request again
		auto Result = co_await mp_HttpClientActor(&CHttpClientActor::f_SendRequest, fg_Move(Request));

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub upload request"_f << _ErrorDescription, Result, {});

		auto CaptureScope = co_await g_CaptureExceptions;

		co_return CJsonSorted::fs_FromString(Result.m_Body);
	}

	auto CGitHostingProvider_GitHub::fp_PublicDownloadFile(CStr _Url, TCActorFunctor<TCFuture<void> (CByteVector _Data)> _fWriteData, CStr _ErrorDescription, uint32 _ExpectedStatus)
		-> TCFuture<void>
	{
		CHttpClientActor::CRequest Request;

		Request.m_URL = _Url;
		Request.m_Method = CHttpClientActor::EMethod_GET;
		Request.m_Headers = fsp_GetPublicRestHeaders();
		Request.m_Headers["Accept"] = "application/octet-stream";

		auto &ReceiveData = Request.f_AsyncReceive();
		ReceiveData.m_fWrite = fg_Move(_fWriteData);

		Request.m_bFollowRedirects = true;

		// Streamed, so not through fp_Request, which can send a request again
		auto Result = co_await mp_HttpClientActor(&CHttpClientActor::f_SendRequest, fg_Move(Request));

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub public download request"_f << _ErrorDescription, Result, {});

		co_return {};
	}

	auto CGitHostingProvider_GitHub::fp_RestApiDownloadFile
		(
			CStr _Path
			, TCActorFunctor<TCFuture<void> (CByteVector _Data)> _fWriteData
			, CStr _ErrorDescription
			, uint32 _ExpectedStatus
			, CStr _Accept
		)
		-> TCFuture<void>
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		CHttpClientActor::CRequest Request;

		Request.m_URL = Url.f_Encode();
		Request.m_Method = CHttpClientActor::EMethod_GET;
		Request.m_Headers = co_await fp_GetRestHeaders();
		Request.m_Headers["Accept"] = _Accept;

		auto &ReceiveData = Request.f_AsyncReceive();
		ReceiveData.m_fWrite = fg_Move(_fWriteData);

		Request.m_bFollowRedirects = true;

		// Streamed, so not through fp_Request, which can send a request again
		auto Result = co_await mp_HttpClientActor(&CHttpClientActor::f_SendRequest, fg_Move(Request));

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub download request"_f << _ErrorDescription, Result, {});

		co_return {};
	}

	TCFuture<void> CGitHostingProvider_GitHub::fp_RestApiDelete(CStr _Path, CStr _ErrorDescription, uint32 _ExpectedStatus)
	{
		DMibRequire(!_Path.f_StartsWith("/"));

		NWeb::NHTTP::CUrl Url("https://api.github.com/{}"_f << _Path);

		CStr PageUrl = Url.f_Encode();

		auto Result = co_await fp_Request
			(
				CGitHubRequestLimiter::mc_WritePoints
				, ERequestAuthorization::mc_AccessToken
				, ERequestApi::mc_Rest
				, ERequestIdempotency::mc_Idempotent
				, [this, PageUrl](CStr const &_Authorization)
				{
					return mp_HttpClientActor(&CHttpClientActor::f_Delete, PageUrl, fsp_WithAuthorization(fsp_GetPublicRestHeaders(), _Authorization)).f_Call();
				}
			)
		;

		if (Result.m_StatusCode != _ExpectedStatus)
			co_return fp_GetRestError("{}: GitHub delete request"_f << _ErrorDescription, Result, {});

		co_return {};
	}
}
