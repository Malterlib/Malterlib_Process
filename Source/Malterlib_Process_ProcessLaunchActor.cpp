// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Concurrency/AsyncDestroy>
#include <Mib/Concurrency/ActorFunctorWeak>
#include <Mib/Concurrency/ActorSubscription>
#include <Mib/Concurrency/ActorSequencerActor>
#include <Mib/Concurrency/LogError>
#include <Mib/Process/StdInActor>

#include "Malterlib_Process_ProcessLaunchActor.h"
#include "Malterlib_Process_ProcessLaunchUnhandledOutput.h"

namespace NMib::NProcess
{
	static NThread::CMutual gs_StdOutLogLock;
	struct CProcessLaunchActor::CInternal : public NConcurrency::CActorInternal
	{
		struct CPendingStop
		{
			NFunction::TCFunctionMovable<void (uint32 _ExitCode)> m_fOnStop;
			NFunction::TCFunctionMovable<void ()> m_fOnException;
			EStop m_Stop = EStop::mc_Process; // Applied when the process launches, if it had not when the stop was requested
			bool m_bStopRun;
		};

		void f_Stop(EStop _Stop);
		NConcurrency::TCFuture<void> f_RunBlocking(NFunction::TCFunctionMovable<void (NStorage::TCSharedPointer<CProcessLaunch> const &_pProcessLaunch)> _fSend);

		NStorage::TCSharedPointer<CProcessLaunch> m_pProcessLaunch;
		NConcurrency::TCActorFunctorWeak<NConcurrency::TCFuture<void> (CProcessLaunchStateChangeVariant _State, fp64 _TimeSinceStart)> m_fOnStateChange;
		NConcurrency::TCActorFunctorWeak<NConcurrency::TCFuture<void> (EProcessLaunchOutputType _OutputType, NMib::NStr::CStr _Output)> m_fOnOutput;
		NConcurrency::TCActorFunctorWeak<NConcurrency::TCFuture<void> (EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector _Output)> m_fOnOutputBinary;

		NContainer::TCLinkedList<CPendingStop> m_PendingProcessStops;

		NConcurrency::CSequencer m_SendSequencer{"ProcessLaunchSend"};

		EProcessLaunchCloseFlag m_DestructFlags = EProcessLaunchCloseFlag_None;
		uint32 m_ExitCode = 0;

		bool m_bProcessRunning = false;
		bool m_bProcessExited = false;
		bool m_bConstructed = false;
	};

	CProcessLaunchActor::CProcessLaunchActor()
		: mp_pInternal{fg_Construct()}
	{
	}

	CProcessLaunchActor::~CProcessLaunchActor()
	{
	}

	bool CProcessLaunchActor::fp_WillFilterOutput()
	{
		return false;
	}

	void CProcessLaunchActor::fp_FilterOutput(EProcessLaunchOutputType _OutputType, NMib::NStr::CStr &o_Output)
	{
	}

	void CProcessLaunchActor::fp_ModifyLaunch(CLaunch &o_Launch)
	{
	}

	// None of these close the launch, as stdin is sent on other threads and the launch is closed once the sends are done
	void CProcessLaunchActor::CInternal::f_Stop(EStop _Stop)
	{
		switch (_Stop)
		{
		case EStop::mc_Process: m_pProcessLaunch->f_StopProcess(); break;
		case EStop::mc_ProcessGroup: m_pProcessLaunch->f_StopProcessGroup(); break;
		case EStop::mc_TerminateProcessTree: m_pProcessLaunch->f_TerminateProcessTree(); break;
		}
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::fp_Destroy()
	{
		if (!mp_pInternal)
			co_return {}; // Not yet launched

		auto &Internal = *mp_pInternal;
		if (!Internal.m_pProcessLaunch || Internal.m_bProcessExited)
		{
			// Descendants can outlive the process, and keep a stdin send blocked that holds the launch
			if (Internal.m_pProcessLaunch && (Internal.m_DestructFlags & EProcessLaunchCloseFlag_TerminateProcessTree))
			{
				try
				{
					Internal.f_Stop(EStop::mc_TerminateProcessTree);
				}
				catch ([[maybe_unused]] NException::CException const &_Exception)
				{
					DMibLogWithCategory(ProcessLaunch, Error, "Failed to terminate the process tree: {}", _Exception.f_GetErrorStr());
				}
			}

			fg_Move(Internal.m_fOnStateChange).f_Destroy().f_DiscardResult();
			fg_Move(Internal.m_fOnOutput).f_Destroy().f_DiscardResult();
			fg_Move(Internal.m_fOnOutputBinary).f_Destroy().f_DiscardResult();
			Internal.m_PendingProcessStops.f_Clear();
			co_return {};
		}

		// A soft stop only signals the direct child and orphans anything it started
		auto Stop = (Internal.m_DestructFlags & EProcessLaunchCloseFlag_TerminateProcessTree) ? EStop::mc_TerminateProcessTree : EStop::mc_Process;

		bool bStopRun = false;
		if (Internal.m_bProcessRunning)
		{
			try
			{
				Internal.f_Stop(Stop);
			}
			catch (NException::CException const &)
			{
				co_return {};
			}
			bStopRun = true;
		}

		auto &Pending = Internal.m_PendingProcessStops.f_Insert();
		NConcurrency::TCPromiseFuturePair<void> PendingStopPromise;
		Pending.m_Stop = Stop;
		Pending.m_bStopRun = bStopRun;
		Pending.m_fOnStop = [PendingStopPromise = PendingStopPromise.m_Promise](uint32 _ExitCode)
			{
				PendingStopPromise.f_SetResult();
			}
		;
		Pending.m_fOnException = [PendingStopPromise = fg_Move(PendingStopPromise.m_Promise)]()
			{
				PendingStopPromise.f_SetCurrentException();
			}
		;

		// The exit comes after the output that waits for the callbacks. A callback actor that holds its output callbacks until this teardown is done
		// waits for itself, as a synchronous actor call does, and actors are never called synchronously.
		co_await fg_Move(PendingStopPromise.m_Future);

		co_await fg_Move(Internal.m_SendSequencer).f_Destroy().f_Wrap() > NConcurrency::fg_LogError("ProcessLaunch", "Failed to destroy send sequencer");

		co_return {};
	}

	CProcessLaunchActor::CLaunch::CLaunch(CProcessLaunchParams const &_Params)
		: m_Params{_Params}
	{
	}

	CProcessLaunchActor::CSimpleLaunch::CSimpleLaunch(CProcessLaunchParams const &_Params, ESimpleLaunchFlag _Flags)
		: CLaunch{_Params}
	{
		m_SimpleFlags = _Flags;
	}

	CProcessLaunchActor::CSimpleLaunch::CSimpleLaunch(NStr::CStr const &_Executable, NContainer::TCVector<NStr::CStr> const &_Params, NStr::CStr const &_WorkingDir, ESimpleLaunchFlag _Flags)
		: CSimpleLaunch{CProcessLaunchParams::fs_LaunchExecutable(_Executable, _Params, _WorkingDir, {}), _Flags}
	{
		m_Params.m_bAllowExecutableLocate = true;
		m_Params.m_bShowLaunched = false;
	}

	NConcurrency::TCFuture<CProcessLaunchActor::CSimpleLaunchResult> CProcessLaunchActor::f_LaunchSimple(CSimpleLaunch _SimpleLaunch)
	{
		using namespace NStr;

		struct CState
		{
			NConcurrency::TCPromise<CProcessLaunchActor::CSimpleLaunchResult> m_Promise;
			NConcurrency::CActorSubscription m_Subscription;
			CProcessLaunchActor::CSimpleLaunchResult m_LaunchResult;
			ESimpleLaunchFlag m_SimpleFlags = ESimpleLaunchFlag_None;
			NConcurrency::TCActor<CStdInActor> m_StdInActor;
			NConcurrency::CActorSubscription m_StdInSubscription;
			NContainer::CIOByteVector m_StdInBuffer;
			bool m_bLaunched = false;
		};

		NStorage::TCSharedPointer<CState> pState = fg_Construct();

		if (_SimpleLaunch.m_Params.m_fOnOutput)
			co_return DMibErrorInstance("On output cannot be specified for simple launch");
		if (_SimpleLaunch.m_Params.m_fOnStateChange)
			co_return DMibErrorInstance("On state change cannot be specified for simple launch");

		CStr LogName;
		if (_SimpleLaunch.m_ToLog & ELogFlag_OtherError)
		{
			if (_SimpleLaunch.m_LogName.f_IsEmpty())
				LogName = NFile::CFile::fs_GetFileNoExt(_SimpleLaunch.m_Params.m_Target);
			else
				LogName = _SimpleLaunch.m_LogName;
		}

		auto fLogError = [ToLog = _SimpleLaunch.m_ToLog, LogName](CStr const &_Error)
			{
				if (ToLog & ELogFlag_OtherError)
				{
					if (ToLog & ELogFlag_AdditionallyOutputToStdErr)
					{
						DMibLock(gs_StdOutLogLock);
						DMibConErrOut("{}: {}\n", LogName, _Error);
					}

					DMibLogWithCategoryStr(LogName, Error, "{}", _Error);
				}
			}
		;

		auto fSendStdInBuffer = [pState, this, fLogError]
			{
				if (!pState->m_bLaunched || pState->m_StdInBuffer.f_IsEmpty())
					return;

				f_SendStdInBinary(fg_Move(pState->m_StdInBuffer)) > [fLogError](NConcurrency::TCAsyncResult<void> &&_Result)
					{
						if (!_Result)
							fLogError("Failed to send StdIn to child: {}"_f << _Result.f_GetExceptionStr());
					}
				;
			}
		;

		if (_SimpleLaunch.m_SimpleFlags & ESimpleLaunchFlag_ForwardStdInput)
		{
			pState->m_StdInActor = fg_Construct();
			pState->m_StdInActor
				(
					&CStdInActor::f_RegisterForInputBinary
					, NConcurrency::g_ActorFunctor / [pState, fLogError, fSendStdInBuffer]
					(EStdInReaderOutputType _Type, NContainer::CIOByteVector _Input, CStr _Error) mutable -> NConcurrency::TCFuture<void>
					{
						if (_Type == EStdInReaderOutputType_StdIn)
						{
							pState->m_StdInBuffer.f_Insert(_Input);
							fSendStdInBuffer();
						}
						else if (_Type == EStdInReaderOutputType_GeneralError)
							fLogError("Failed to read std in: {}"_f << _Error);

						co_return {};
					}
					, EStdInReaderFlag_None
					, 1024 * 1024
				)
				> [pState, fLogError](NConcurrency::TCAsyncResult<NConcurrency::CActorSubscription> &&_Result)
				{
					if (!_Result)
						fLogError("Failed to open StdIn actor: {}"_f << _Result.f_GetExceptionStr());
					else if (!pState->m_Promise.f_IsSet())
						pState->m_StdInSubscription = fg_Move(*_Result);
				}
			;
		}

		pState->m_SimpleFlags = _SimpleLaunch.m_SimpleFlags;

		CLaunch Params{_SimpleLaunch};
		Params.m_Params.m_fOnStateChange = [pState, fSendStdInBuffer, bSeparateStdErr = _SimpleLaunch.m_Params.m_bSeparateStdErr]
			(CProcessLaunchStateChangeVariant const &_StateChange, fp64 _TimeSinceLaunch)
			{
				switch (_StateChange.f_GetTypeID())
				{
				case EProcessLaunchState_Launched:
					{
						pState->m_bLaunched = true;
						fSendStdInBuffer();
					}
					break;
				case EProcessLaunchState_LaunchFailed:
					{
						pState->m_StdInSubscription.f_Clear();
						pState->m_Promise.f_SetException(DMibErrorInstance(fg_Format("Launch failed: {}", _StateChange.f_Get<EProcessLaunchState_LaunchFailed>())));
						pState->m_Subscription.f_Clear();
					}
					break;
				case EProcessLaunchState_Exited:
					{
						pState->m_StdInSubscription.f_Clear();

						int32 ExitCode = _StateChange.f_Get<EProcessLaunchState_Exited>();
						if (ExitCode && (pState->m_SimpleFlags & ESimpleLaunchFlag_GenerateExceptionOnNonZeroExitCode))
						{
							pState->m_Promise.f_SetException
								(
									DMibErrorInstance
									(
										fg_Format
										(
											"Launch exited with {} (0x{nfh,sj8,sf0}): {}"
											, ExitCode
											, uint32(ExitCode)
											, (bSeparateStdErr ? pState->m_LaunchResult.f_GetErrorOut() : pState->m_LaunchResult.f_GetCombinedOut()).f_Trim()
										)
									)
								)
							;
						}
						else
						{
							pState->m_LaunchResult.m_ExitCode = ExitCode;
							pState->m_Promise.f_SetResult(fg_Move(pState->m_LaunchResult));
						}
						pState->m_Subscription.f_Clear();
					}
					break;
				}
			}
		;

		Params.m_Params.m_fOnOutput = [pState](EProcessLaunchOutputType _OutputType, CStr const &_Output)
			{
				auto &OutputEntry = pState->m_LaunchResult.m_Output.f_Insert();
				OutputEntry.m_Type = _OutputType;
				OutputEntry.m_Output = _Output;
			}
		;

		pState->m_Subscription = co_await f_Launch(Params, fg_ThisActor(this));

		co_return co_await pState->m_Promise.f_Future();
	}

	NConcurrency::TCFuture<NConcurrency::CActorSubscription> CProcessLaunchActor::f_Launch(CLaunch _Launch, NConcurrency::TCActor<NConcurrency::CActor> _CallbackActor)
	{
		DMibRequire(!mp_pInternal->m_bConstructed);

		mp_pInternal->m_bConstructed = true;

		auto &Internal = *mp_pInternal;
		Internal.m_DestructFlags = _Launch.m_DestructFlags;

		CLaunch Launch = _Launch;
		fp_ModifyLaunch(Launch);

		struct CState
		{
			~CState()
			{
				f_FlushOutput();
			}

#if (DMibSysLogSeverities) != 0
			static NMib::NLog::CSysLogCatScope fs_LogScope(NStr::CStr const &_LogName)
			{
				return NMib::NLog::CSysLogCatScope{NMib::fg_GetSys()->f_GetLogger(), _LogName};
			}

			NMib::NLog::CSysLogCatScope f_LogScope() const
			{
				return NMib::NLog::CSysLogCatScope{NMib::fg_GetSys()->f_GetLogger(), m_LogName};
			}
#endif

			void f_FlushOutput()
			{
				f_ProcessOutput(EProcessLaunchOutputType_StdOut, true);
				f_ProcessOutput(EProcessLaunchOutputType_StdErr, true);
				f_ProcessOutput(EProcessLaunchOutputType_GeneralError, true);
				f_ProcessOutput(EProcessLaunchOutputType_TerminateMessage, true);
			}

			// Passed on as read, without the filtering, whole line buffering and logging of f_ProcessOutput, which work on text
			void f_DispatchBinaryOutput(EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector const &_Output)
			{
				auto ThisActor = m_ThisWeak.f_Lock();
				if (!ThisActor)
					return; // Already deleted

				NStorage::TCSharedPointer<NPrivate::CUnhandledOutput::CBytes> pUnhandled = fg_Construct(m_pUnhandledOutput, _Output.f_GetLen());
				NConcurrency::g_Dispatch(ThisActor) / [pThis = m_pThis, _OutputType, Output = _Output, pUnhandled = fg_Move(pUnhandled)]() mutable
					{
						auto &Internal = *pThis->mp_pInternal;
						if (Internal.m_fOnOutputBinary)
							fs_KeepUnhandledUntilDone(Internal.m_fOnOutputBinary(_OutputType, fg_Move(Output)), fg_Move(pUnhandled));
					}
					> NConcurrency::g_DiscardResult
				;
			}

			// The number of bytes at the end of _Output that begin a UTF-8 character without its last byte, at most 3
			static aint fs_IncompleteUTF8SuffixLength(NStr::CStr const &_Output)
			{
				aint nChars = _Output.f_GetLen();
				auto *pChars = (uch8 const *)_Output.f_GetStr();
				for (aint nFromEnd = 1; nFromEnd <= fg_Min(nChars, aint(3)); ++nFromEnd)
				{
					uch8 Char = pChars[nChars - nFromEnd];
					if ((Char & 0xC0) == 0x80)
						continue;

					if ((Char & 0xC0) != 0xC0)
						return 0;

					aint nSequenceChars = 4;
					if ((Char & 0xE0) == 0xC0)
						nSequenceChars = 2;
					else if ((Char & 0xF0) == 0xE0)
						nSequenceChars = 3;

					return nSequenceChars > nFromEnd ? nFromEnd : 0;
				}

				return 0;
			}

			void f_ProcessOutput(EProcessLaunchOutputType _OutputType, bool _bFlush)
			{
				if (!m_bWholeLineOutput)
					_bFlush = true;

				NStr::CStr Output;

				if (_bFlush)
				{
					Output = fg_Move(m_OutputBuffers[_OutputType]);
					m_OutputBuffersParsedChars[_OutputType] = 0;
				}
				else
				{
					auto &OutputBuffer = m_OutputBuffers[_OutputType];
					auto *pParse = OutputBuffer.f_GetStr();
					auto *pFinishedOutput = pParse;
					auto *pStartParse = pParse;
					pParse += m_OutputBuffersParsedChars[_OutputType];
					while (*pParse)
					{
						NStr::fg_ParseToEndOfLine(pParse);
						auto *pEndOfLine = pParse;
						NStr::fg_ParseEndOfLine(pParse);
						if (pParse != pEndOfLine)
							pFinishedOutput = pParse;
						else
							break;
					}
					umint nFinishedChars = pFinishedOutput - pStartParse;
					if (OutputBuffer.f_GetLen() - nFinishedChars > mc_MaxUnfinishedLineLength)
					{
						// The launched process isn't trusted to end its lines, so a line that never ends must not grow the buffer without bound.
						// A line longer than the limit is passed on as finished, in pieces that line based consumers see as lines of their own, and
						// standard processes don't write such lines. An incomplete UTF-8 character stays for the next read.
						// Whole line output is text: a NUL byte ends it in this buffer and in the consumers of the output.
						nFinishedChars = OutputBuffer.f_GetLen() - fs_IncompleteUTF8SuffixLength(OutputBuffer);
					}
					else if (!nFinishedChars)
					{
						m_OutputBuffersParsedChars[_OutputType] = pParse - pStartParse;
						return;
					}
					Output = OutputBuffer.f_Extract(0, nFinishedChars);
					fg_StrDelete(OutputBuffer, 0, nFinishedChars);
					m_OutputBuffersParsedChars[_OutputType] = 0;
				}

				if (Output.f_IsEmpty())
					return;

				auto ThisActor = m_ThisWeak.f_Lock();
				if (!ThisActor)
					return; // Already deleted

				NStorage::TCSharedPointer<NPrivate::CUnhandledOutput::CBytes> pUnhandled = fg_Construct(m_pUnhandledOutput, Output.f_GetLen());
				NConcurrency::g_Dispatch(ThisActor) / [pThis = m_pThis, _OutputType, Output = fg_Move(Output), ToLog = m_ToLog, LogName = m_LogName, pUnhandled = fg_Move(pUnhandled)]
					() mutable
					{
						auto &Internal = *pThis->mp_pInternal;
						pThis->fp_FilterOutput(_OutputType, Output);
						if (Output.f_IsEmpty())
							return;

						switch (_OutputType)
						{
						case EProcessLaunchOutputType_StdOut:
							{
								if (ToLog & ELogFlag_StdOut)
								{
									if (ToLog & ELogFlag_AdditionallyOutputToStdErr)
									{
										DMibLock(gs_StdOutLogLock);
										DMibConErrOut("{}: {}\n", LogName, Output.f_TrimRight());
									}
#if (DMibSysLogSeverities) != 0
									auto LogScope = fs_LogScope(LogName);
									DMibLogOperation(StdOut);
									DMibLog(Info, "{}", Output.f_TrimRight());
#endif
								}
								break;
							}
						case EProcessLaunchOutputType_StdErr:
							{
								if (ToLog & ELogFlag_StdErr)
								{
									if (ToLog & ELogFlag_AdditionallyOutputToStdErr)
									{
										DMibLock(gs_StdOutLogLock);
										if (ToLog & ELogFlag_AdditionallyOutputToStdErrDirectStdErr)
											DMibConErrOut("{}", Output);
										else
											DMibConErrOut("{}: {}\n", LogName, Output.f_TrimRight());
									}
#if (DMibSysLogSeverities) != 0
									auto LogScope = fs_LogScope(LogName);
									DMibLogOperation(StdErr);
									DMibLog(Error, "{}", Output.f_TrimRight());
#endif
								}
								break;
							}
						default:
							{
								if (ToLog & ELogFlag_OtherError)
								{
									if (ToLog & ELogFlag_AdditionallyOutputToStdErr)
									{
										DMibLock(gs_StdOutLogLock);
										DMibConErrOut("{}: {}\n", LogName, Output.f_TrimRight());
									}
#if (DMibSysLogSeverities) != 0
									auto LogScope = fs_LogScope(LogName);
									DMibLog(Error, "{}", Output.f_TrimRight());
#endif
								}
								break;
							}
						}

						if (Internal.m_fOnOutput)
							fs_KeepUnhandledUntilDone(Internal.m_fOnOutput(_OutputType, Output), fg_Move(pUnhandled));
					}
					> NConcurrency::g_DiscardResult
				;
			}

			// The output counts as unhandled from its read until the future of its callback has completed, also when the callback failed or its
			// actor is gone, as nothing is left to handle it then. The count ends where the future completes, without a call back to this actor.
			static void fs_KeepUnhandledUntilDone(NConcurrency::TCFuture<void> &&_Future, NStorage::TCSharedPointer<NPrivate::CUnhandledOutput::CBytes> &&_pUnhandled)
			{
				fg_Move(_Future) > NConcurrency::g_DirectResult / [pUnhandled = fg_Move(_pUnhandled)](NConcurrency::TCAsyncResult<void> &&_Result)
					{
						pUnhandled->f_Handled();
					}
				;
			}

			NStorage::CIntrusiveRefCount m_RefCount;
			NStorage::TCSharedPointer<NPrivate::CUnhandledOutput> m_pUnhandledOutput; // Counts the output from its read until its callbacks have completed
			ELogFlag m_ToLog = ELogFlag_None;
			NStr::CStr m_LogName;
			NStr::CStr m_OutputBuffers[EProcessLaunchOutputType_Max];
			umint m_OutputBuffersParsedChars[EProcessLaunchOutputType_Max] = {};
			NConcurrency::TCWeakActor<CProcessLaunchActor> m_ThisWeak;
			CProcessLaunchActor *m_pThis = nullptr;
			bool m_bWholeLineOutput = true;
		};

		NStorage::TCSharedPointer<CState> pState = fg_Construct();

		pState->m_bWholeLineOutput = Launch.m_bWholeLineOutput;
		pState->m_ThisWeak = fg_ThisActor(this);
		pState->m_pThis = this;
		pState->m_ToLog = Launch.m_ToLog;

		// With the default limit, an output callback that waits synchronously for a stdin send to this actor would deadlock, but actors are never
		// called synchronously
		pState->m_pUnhandledOutput = fg_Construct(Launch.m_Params.m_MaxUnhandledOutputBytes);

		if (Launch.m_ToLog & ELogFlag_All)
		{
			if (Launch.m_LogName.f_IsEmpty())
				pState->m_LogName = NFile::CFile::fs_GetFileNoExt(Launch.m_Params.m_Target);
			else
				pState->m_LogName = Launch.m_LogName;
		}

		CProcessLaunchParams Params = Launch.m_Params;

		Params.m_fDispatcher.f_Clear();

		if (Params.m_fOnStateChange)
		{
			Internal.m_fOnStateChange = NConcurrency::g_ActorFunctorWeak(_CallbackActor) / [fOnStateChange = fg_Move(Params.m_fOnStateChange)]
				(CProcessLaunchStateChangeVariant _State, fp64 _TimeSinceStart) -> NConcurrency::TCFuture<void>
				{
					fOnStateChange(_State, _TimeSinceStart);

					co_return {};
				}
			;
		}

		Params.m_fOnStateChange = [this, pState, ThisWeak = fg_ThisActor(this).f_Weak()](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
			{
				auto ThisActor = ThisWeak.f_Lock();
				if (!ThisActor)
					return; // Already deleted

				auto LaunchState = _State.f_GetTypeID();
				if (LaunchState == NProcess::EProcessLaunchState_Exited || LaunchState == NProcess::EProcessLaunchState_LaunchFailed)
					pState->f_FlushOutput();

				ThisActor.f_Bind<&CActor::f_Dispatch>
					(
						NFunction::TCFunctionMovable<void ()>
						(
							[this, _TimeSinceStart, State = _State, pState]
							{
								auto &Internal = *mp_pInternal;

								if (Internal.m_fOnStateChange)
									Internal.m_fOnStateChange.f_CallDiscard(State, _TimeSinceStart);

								switch (State.f_GetTypeID())
								{
								case NProcess::EProcessLaunchState_Exited:
									{
										uint32 ExitCode = State.f_Get<NProcess::EProcessLaunchState_Exited>();

#if (DMibSysLogSeverities) != 0
										if (!ExitCode)
										{
											if (pState->m_ToLog & ELogFlag_Info)
											{
												auto LogScope = pState->f_LogScope();
												DMibLog(Info, "Launch finished successfully");
											}
										}
										else
										{
											if (pState->m_ToLog & ELogFlag_ErrorExit)
											{
												auto LogScope = pState->f_LogScope();
												DMibLog(Error, "Launch exited with error code: {}", ExitCode);
											}
										}
#endif

										for (auto &Pending : Internal.m_PendingProcessStops)
											Pending.m_fOnStop(ExitCode);

										Internal.m_PendingProcessStops.f_Clear();
										Internal.m_ExitCode = ExitCode;
										Internal.m_bProcessExited = true;
									}
									break;
								case NProcess::EProcessLaunchState_Launched:
									{
#if (DMibSysLogSeverities) != 0
										if (pState->m_ToLog & ELogFlag_Info)
										{
											auto LogScope = pState->f_LogScope();
											DMibLog(Info, "Launched");
										}
#endif
										Internal.m_bProcessRunning = true;
										if (Internal.m_pProcessLaunch)
										{
											for (auto iPending = Internal.m_PendingProcessStops.f_GetIterator(); iPending;)
											{
												auto &Pending = *iPending;
												++iPending;
												if (Pending.m_bStopRun)
													continue;
												try
												{
													Internal.f_Stop(Pending.m_Stop);
												}
												catch (...)
												{
													Pending.m_fOnException();
													Internal.m_PendingProcessStops.f_Remove(Pending);
													continue;
												}
												Pending.m_bStopRun = true;
											}
										}
									}
									break;
								case NProcess::EProcessLaunchState_LaunchFailed:
									{
#if (DMibSysLogSeverities) != 0
										if (pState->m_ToLog & ELogFlag_OtherError)
										{
											auto LogScope = pState->f_LogScope();
											DMibLog(Error, "Launch failed: {}", State.f_Get<EProcessLaunchState_LaunchFailed>());
										}
#endif
										for (auto &Pending : Internal.m_PendingProcessStops)
											Pending.m_fOnStop(-1);

										Internal.m_PendingProcessStops.f_Clear();
										Internal.m_ExitCode = -1;
										Internal.m_bProcessExited = true;
									}
									break;
								}
							}
						)
					)
					.f_DiscardResult()
				;
			}
		;

		if (fp_WillFilterOutput() || Params.m_fOnOutput || (pState->m_ToLog & (ELogFlag_StdOut | ELogFlag_StdErr | ELogFlag_Error)))
		{
			if (Params.m_fOnOutput)
			{
				Internal.m_fOnOutput = NConcurrency::g_ActorFunctorWeak(_CallbackActor) / [fOnOutput = fg_Move(Params.m_fOnOutput)]
					(EProcessLaunchOutputType _OutputType, NMib::NStr::CStr _Output) -> NConcurrency::TCFuture<void>
					{
						fOnOutput(_OutputType, _Output);

						co_return {};
					}
				;
			}

			Params.m_fOnOutput = [pState](EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					DMibFastCheck(_OutputType < EProcessLaunchOutputType_Max);
					pState->m_OutputBuffers[_OutputType] += _Output;
					pState->f_ProcessOutput(_OutputType, false);
				}
			;
		}

		if (Params.m_fOnOutputBinary)
		{
			Internal.m_fOnOutputBinary = NConcurrency::g_ActorFunctorWeak(_CallbackActor) / [fOnOutputBinary = fg_Move(Params.m_fOnOutputBinary)]
				(EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector _Output) -> NConcurrency::TCFuture<void>
				{
					fOnOutputBinary(_OutputType, _Output);

					co_return {};
				}
			;

			Params.m_fOnOutputBinary = [pState](EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector const &_Output)
				{
					pState->f_DispatchBinaryOutput(_OutputType, _Output);
				}
			;
		}

		try
		{
#if (DMibSysLogSeverities) != 0
			if (pState->m_ToLog & ELogFlag_Info)
			{
				auto LogScope = pState->f_LogScope();
				// The actor submits the formatted command line without redacting secrets. Pass secrets through the process environment or files.
				DMibLog(Info, "Launching: {}", CProcessLaunchParams::fs_GetLogCommandLine(Params.m_Target, Params.m_Parameters));
			}
#endif

			CProcessLaunch ProcessLaunch(Params, Launch.m_DestructFlags, pState->m_pUnhandledOutput);
			Internal.m_pProcessLaunch = fg_Construct(fg_Move(ProcessLaunch));
			co_return NConcurrency::g_ActorSubscription / [this]() -> NConcurrency::TCFuture<void>
				{
					auto &Internal = *mp_pInternal;
					NConcurrency::TCFutureVector<void> Results;

					if (!Internal.m_fOnOutput.f_IsEmpty())
						fg_Move(Internal.m_fOnOutput).f_Destroy() > Results;

					if (!Internal.m_fOnOutputBinary.f_IsEmpty())
						fg_Move(Internal.m_fOnOutputBinary).f_Destroy() > Results;

					if (!Internal.m_fOnStateChange.f_IsEmpty())
						fg_Move(Internal.m_fOnStateChange).f_Destroy() > Results;

					co_await fg_AllDoneWrapped(Results);

					co_return {};
				}
			;
		}
		catch (NException::CException const &_Exception)
		{
			(void)_Exception;
#if (DMibSysLogSeverities) != 0
			if (pState->m_ToLog & ELogFlag_OtherError)
			{
				auto LogScope = pState->f_LogScope();
				DMibLog(Error, "Exception launching: {}", _Exception.f_GetErrorStr());
			}
#endif
			co_return NException::fg_CurrentException();
		}
		catch (...)
		{
			co_return NException::fg_CurrentException();
		}
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::CInternal::f_RunBlocking(NFunction::TCFunctionMovable<void (NStorage::TCSharedPointer<CProcessLaunch> const &_pProcessLaunch)> _fSend)
	{
		if (!m_pProcessLaunch)
			co_return {};

		auto SequencerSubscription = co_await m_SendSequencer.f_Sequence();

		auto BlockingActorCheckout = NConcurrency::fg_BlockingActor();

		// Dispatch on separate thread actor as this can block
		co_await
			(
				NConcurrency::g_Dispatch(BlockingActorCheckout) / [fSend = fg_Move(_fSend), pProcessLaunch = m_pProcessLaunch]() mutable
				{
					fSend(pProcessLaunch);
				}
			)
		;

		co_return {};
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::f_SendStdInBinary(NContainer::CIOByteVector _Data) const
	{
		auto &Internal = *mp_pInternal;
		return Internal.f_RunBlocking
			(
				[_Data](NStorage::TCSharedPointer<CProcessLaunch> const &_pProcessLaunch)
				{
					// The launch also reports the error as general error output
					NStr::CStr Error = _pProcessLaunch->fp_SendStdInBinary(_Data);
					if (!Error.f_IsEmpty())
						DMibError(Error);
				}
			)
		;
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::f_SendStdIn(NMib::NStr::CStrIO _Data) const
	{
		auto &Internal = *mp_pInternal;
		return Internal.f_RunBlocking
			(
				[_Data](NStorage::TCSharedPointer<CProcessLaunch> const &_pProcessLaunch)
				{
					// The launch also reports the error as general error output
					NStr::CStr Error = _pProcessLaunch->fp_SendStdIn(_Data);
					if (!Error.f_IsEmpty())
						DMibError(Error);
				}
			)
		;
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::f_CloseStdIn() const
	{
		auto &Internal = *mp_pInternal;
		return Internal.f_RunBlocking
			(
				[](NStorage::TCSharedPointer<CProcessLaunch> const &_pProcessLaunch)
				{
					_pProcessLaunch->f_CloseStdIn();
				}
			)
		;
	}

	NConcurrency::TCFuture<void> CProcessLaunchActor::f_Signal(int32 _Signal) const
	{
		auto &Internal = *mp_pInternal;
		if (!Internal.m_pProcessLaunch)
			co_return {};

		if (Internal.m_bProcessRunning)
		{
#ifdef DPlatformFamily_Windows
			co_return DMibErrorInstance("Signal is not supported on Windows");
#else
			try
			{
				Internal.m_pProcessLaunch->f_Signal(_Signal);
			}
			catch (NException::CException const &)
			{
				co_return NException::fg_CurrentException();
			}
#endif
		}

		co_return {};
	}

	NConcurrency::TCFuture<uint32> CProcessLaunchActor::fp_StopProcess(EStop _Stop) const
	{
		auto &Internal = *mp_pInternal;
		if (!Internal.m_pProcessLaunch)
			co_return 0;

		// There is no exit left to wait for, but descendants can outlive the process
		if (Internal.m_bProcessExited)
		{
			if (_Stop == EStop::mc_TerminateProcessTree)
			{
				try
				{
					Internal.f_Stop(_Stop);
				}
				catch (NException::CException const &)
				{
					co_return NException::fg_CurrentException();
				}
			}

			co_return Internal.m_ExitCode;
		}

		bool bStopRun = false;

		if (Internal.m_bProcessRunning)
		{
			try
			{
				Internal.f_Stop(_Stop);
			}
			catch (NException::CException const &)
			{
				co_return NException::fg_CurrentException();
			}
			bStopRun = true;
		}
		auto &Pending = Internal.m_PendingProcessStops.f_Insert();
		Pending.m_Stop = _Stop;
		Pending.m_bStopRun = bStopRun;

		NConcurrency::TCPromiseFuturePair<uint32> Promise;
		Pending.m_fOnStop = [Promise = Promise.m_Promise](uint32 _ExitCode)
			{
				Promise.f_SetResult(_ExitCode);
			}
		;
		Pending.m_fOnException = [Promise = fg_Move(Promise.m_Promise)]()
			{
				Promise.f_SetCurrentException();
			}
		;

		co_return co_await fg_Move(Promise.m_Future);
	}

	NConcurrency::TCFuture<uint32> CProcessLaunchActor::f_StopProcess() const
	{
		return fp_StopProcess(EStop::mc_Process);
	}

	NConcurrency::TCFuture<uint32> CProcessLaunchActor::f_StopProcessGroup() const
	{
		return fp_StopProcess(EStop::mc_ProcessGroup);
	}

	NConcurrency::TCFuture<uint32> CProcessLaunchActor::f_TerminateProcessTree() const
	{
		return fp_StopProcess(EStop::mc_TerminateProcessTree);
	}

	template <typename tf_CType, typename tf_FToWrap>
	NConcurrency::TCUnsafeFuture<tf_CType> fg_WrapFuture(tf_FToWrap &&_fToWrap)
	{
		try
		{
			co_return _fToWrap();
		}
		catch (...)
		{
			co_return NException::fg_CurrentException();
		}
	}

	NConcurrency::TCFuture<fp64> CProcessLaunchActor::f_GetRunningTime() const
	{
		return fg_WrapFuture<fp64>
			(
				[&]()
				{
					auto &Internal = *mp_pInternal;
					DMibRequire(Internal.m_pProcessLaunch);
					return Internal.m_pProcessLaunch->f_GetRunningTime();
				}
			)
		;
	}

	NConcurrency::TCFuture<CProcessStatistics> CProcessLaunchActor::f_GetExecutionStatistics() const
	{
		return fg_WrapFuture<CProcessStatistics>
			(
				[&]()
				{
					auto &Internal = *mp_pInternal;
					DMibRequire(Internal.m_pProcessLaunch);
					return Internal.m_pProcessLaunch->f_GetExecutionStatistics();
				}
			)
		;
	}

	NConcurrency::TCFuture<CProcessStatistics> CProcessLaunchActor::f_GetMemoryStatistics() const
	{
		return fg_WrapFuture<CProcessStatistics>
			(
				[&]()
				{
					auto &Internal = *mp_pInternal;
					DMibRequire(Internal.m_pProcessLaunch);
					return Internal.m_pProcessLaunch->f_GetMemoryStatistics();
				}
			)
		;
	}

	NConcurrency::TCFuture<CProcessStatistics> CProcessLaunchActor::f_GetOverallExecutionStatistics() const
	{
		return fg_WrapFuture<CProcessStatistics>
			(
				[&]()
				{
					auto &Internal = *mp_pInternal;
					DMibRequire(Internal.m_pProcessLaunch);
					return Internal.m_pProcessLaunch->f_GetOverallExecutionStatistics();
				}
			)
		;
	}

	NConcurrency::TCFuture<CProcessStatistics> CProcessLaunchActor::f_GetOverallMemoryStatistics() const
	{
		return fg_WrapFuture<CProcessStatistics>
			(
				[&]()
				{
					auto &Internal = *mp_pInternal;
					DMibRequire(Internal.m_pProcessLaunch);
					return Internal.m_pProcessLaunch->f_GetOverallMemoryStatistics();
				}
			)
		;
	}

	NStr::CStr CProcessLaunchActor::CSimpleLaunchResult::f_GetStdOut() const
	{
		NStr::CStr Return;
		for (auto &Output : m_Output)
		{
			if (Output.m_Type == EProcessLaunchOutputType_StdOut)
				Return += Output.m_Output;
		}
		return Return;
	}

	NStr::CStr CProcessLaunchActor::CSimpleLaunchResult::f_GetStdErr() const
	{
		NStr::CStr Return;
		for (auto &Output : m_Output)
		{
			if (Output.m_Type == EProcessLaunchOutputType_StdErr)
				Return += Output.m_Output;
		}
		return Return;
	}

	NStr::CStr CProcessLaunchActor::CSimpleLaunchResult::f_GetErrorOut() const
	{
		NStr::CStr Return;
		for (auto &Output : m_Output)
		{
			if (Output.m_Type != EProcessLaunchOutputType_StdOut)
				Return += Output.m_Output;
		}
		return Return;
	}

	NStr::CStr CProcessLaunchActor::CSimpleLaunchResult::f_GetCombinedOut() const
	{
		NStr::CStr Return;
		for (auto &Output : m_Output)
			Return += Output.m_Output;
		return Return;
	}

	auto DMibWorkaroundUBSanSectionErrors CProcessLaunchActor::fs_LaunchSimple(CSimpleLaunch _SimpleLaunch) -> NConcurrency::TCFuture<CSimpleLaunchResult>
	{
		NConcurrency::TCActor<CProcessLaunchActor> LaunchActor{fg_Construct()};

		auto Destroy = co_await fg_AsyncDestroy(LaunchActor);

		co_return co_await LaunchActor(&CProcessLaunchActor::f_LaunchSimple, fg_Move(_SimpleLaunch));
	}
}
