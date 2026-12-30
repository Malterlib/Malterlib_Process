// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Test/Exception>

#include <Mib/Concurrency/ThreadSafeQueue>
#include <Mib/Cryptography/UUID>
#include <Mib/Process/StdIn>
#include <Mib/Process/StdInActor>
#include <Mib/Process/ProcessLaunch>

namespace
{
	using namespace NMib::NTest;
	using namespace NMib::NTime;

	enum EExitResult
	{
		EExitResult_None
		, EExitResult_Exited
		, EExitResult_NotLaunched
	};

	struct CStdIn_Tests : public CTest
	{
		struct CChildResult
		{
			NMib::NStr::CStr m_StdOut;
			NMib::NStr::CStr m_StdErr;
			uint32 m_ExitCode = 66;
		};

		CStdIn_Tests();

		static NMib::NStr::CStr fs_GetTestPath(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_Test);
		static NMib::NProcess::CProcessLaunchParams fs_GetLaunchParams(NMib::NStr::CStr const &_Test = "JustExit", NMib::NStr::CStr const &_TestPath = fg_TestGetCurrentPath());
		static CChildResult fs_RunChild(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_StdIn);
		void f_TestStdIn();
		void f_DoTests();
	};

	CStdIn_Tests::CStdIn_Tests()
	{
	}

	NMib::NStr::CStr CStdIn_Tests::fs_GetTestPath(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_Test)
	{
		if (_Test.f_IsEmpty())
			return NMib::NProcess::CProcessLaunchParams::fs_GetParams({"--test", _TestPath, "--logger", "Null", "--filter-results", "[\"All\"]", "--process-recursive"});
		else
			return NMib::NProcess::CProcessLaunchParams::fs_GetParams({"--test", _TestPath / _Test, "--logger", "Null", "--filter-results", "[\"All\"]", "--process-recursive"});
	}

	NMib::NProcess::CProcessLaunchParams CStdIn_Tests::fs_GetLaunchParams(NMib::NStr::CStr const &_Test, NMib::NStr::CStr const &_TestPath)
	{
		NMib::NProcess::CProcessLaunchParams Params;
		Params.m_Target = NMib::NFile::CFile::fs_GetProgramPath();
		Params.m_Parameters = fs_GetTestPath(_TestPath, _Test);
		return Params;
	}

	CStdIn_Tests::CChildResult CStdIn_Tests::fs_RunChild(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_StdIn)
	{
		NMib::NThread::CMutual Lock;
		CChildResult Result;
		NMib::NProcess::CProcessLaunchParams Params = fs_GetLaunchParams("Child", _TestPath);
		NMib::NThread::CMutual LauncherLock;
		NMib::NThread::CEventAutoReset InputSent;
		NMib::NProcess::CProcessLaunch *pLauncher = nullptr;
		NMib::NStorage::TCUniquePointer<NMib::NThread::CThreadObject> pThreadObject;

		Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
			{
				switch (_State.f_GetTypeID())
				{
				case NMib::NProcess::EProcessLaunchState_Exited: NMib::fg_Volatile(Result.m_ExitCode) = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>(); break;
				case NMib::NProcess::EProcessLaunchState_LaunchFailed:
					{
						{
							DMibLock(Lock);
							Result.m_StdErr += _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>();
						}
						InputSent.f_Signal();
					}
					break;
				case NMib::NProcess::EProcessLaunchState_Launched:
					// The launch callback can run during construction, before the test assigns pLauncher.
					pThreadObject = NMib::NThread::CThreadObject::fs_StartThread
						(
							[&](NMib::NThread::CThreadObject *_pThread) -> aint
							{
								DMibLock(LauncherLock);
								pLauncher->f_SendStdIn(_StdIn);
								pLauncher->f_CloseStdIn();
								InputSent.f_Signal();

								return 0;
							}
							, "TestThread"
						)
					;
					break;
				}
			}
		;
		Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
			{
				DMibLock(Lock);
				if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
					Result.m_StdOut += _Output;
				else
					Result.m_StdErr += _Output;
			}
		;

		{
			LauncherLock.f_Lock();
			NMib::NProcess::CProcessLaunch Launcher(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
			pLauncher = &Launcher;
			LauncherLock.f_Unlock();
			InputSent.f_Wait(); // The child can exit before the thread is done with the launcher
		}

		return Result;
	}

	void CStdIn_Tests::f_TestStdIn()
	{
		DMibTestCategory("General")
		{
			using namespace NMib::NProcess;
			DMibTestSuite("Lifetime")
			{
				NMib::NThread::CMutual InputLock;
				NMib::NStr::CStr Input;
				auto fCreateParams = [&](bool _bExclusive = false)
					{
						auto Params = CStdInReaderParams::fs_Create
							(
								[&](EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
								{
									DMibLock(InputLock);
									Input += _Input;
								}
							)
						;
						if (_bExclusive)
							Params.m_Flags |= EStdInReaderFlag_Exclusive;
						return NMib::fg_Move(Params);
					}
				;

				CStdInReaderParams ExclusiveParams = fCreateParams();
				ExclusiveParams.m_Flags |= EStdInReaderFlag_Exclusive;

				{
					CStdInReader Reader0(fCreateParams());
					CStdInReader Reader1(fCreateParams());
				}
				auto fCreateNormal = [&]
					{
						CStdInReader Reader1(fCreateParams());
					}
				;
				auto fCreateExclusive = [&]
					{
						CStdInReader Reader1(fCreateParams(true));
					}
				;
				{
					DMibTestPath("Shared");
					CStdInReader Reader0(fCreateParams());
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateExclusive()));
					DMibTest(DMibExpr(TCThrowsException<>()) == DMibLExpr(fCreateNormal()));
				}
				{
					DMibTestPath("Exclusive");
					CStdInReader Reader0(fCreateParams(true));
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateExclusive()));
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateNormal()));
				}

				DMibTestCategory("Actor")
				{
					using namespace NMib;
					using namespace NMib::NConcurrency;

					for (bool bBinary : {false, true})
					{
						DMibTestPath(bBinary ? "Binary" : "Text");
						EExecutionPriority Priorities[EPriority_Max] = {EExecutionPriority_Normal, EExecutionPriority_Normal, EExecutionPriority_Normal};
						CConcurrencyManager Manager(Priorities);
						auto Actor = Manager.f_ConstructActor(fg_Construct<CStdInActor>());
						DMibExpect(Actor->f_GetPriority(), ==, EPriority_NormalHighCPU);

						CActorSubscription Subscription;
						if (bBinary)
						{
							auto fOnInput = g_ActorFunctor(Manager.f_GetDirectCallActor()) / []
								(EStdInReaderOutputType _Type, NContainer::CIOByteVector _Input, NStr::CStr _Error) -> TCFuture<void>
								{
									co_return {};
								}
							;
							Subscription = Actor(&CStdInActor::f_RegisterForInputBinary, fg_Move(fOnInput), EStdInReaderFlag_None, umint(1024)).f_CallSync();
						}
						else
						{
							auto fOnInput = g_ActorFunctor(Manager.f_GetDirectCallActor()) / [](EStdInReaderOutputType _Type, NStr::CStrIO _Input) -> TCFuture<void>
								{
									co_return {};
								}
							;
							Subscription = Actor(&CStdInActor::f_RegisterForInput, fg_Move(fOnInput), EStdInReaderFlag_None, umint(1024)).f_CallSync();
						}

						if (Manager.f_GetQueueIoLoop(EPriority_NormalHighCPU, 0))
						{
							TCPromise<bool> OwnLoopActive;
							Manager.f_DispatchToQueue
								(
									EPriority_NormalHighCPU
									, 0
									, [OwnLoopActive, pManager = &Manager](CConcurrencyThreadLocal &_ThreadLocal)
									{
										OwnLoopActive.f_SetResult(pManager->f_GetThreadIoLoop() == pManager->f_GetQueueIoLoop(EPriority_NormalHighCPU, 0));
									}
								)
							;
							DMibExpectTrue(OwnLoopActive.f_Future().f_CallSync());
						}

						Subscription->f_Destroy().f_CallSync();
						fg_Move(Actor).f_Destroy().f_CallSync();
						Manager.f_BlockOnDestroy();
					}
				};
			};
			DMibTestSuite("ReadInput")
			{
				NMib::NThread::CMutual InputLock;
				NMib::NStr::CStr Input;
				auto fCreateParams = [&](bool _bExclusive = false)
					{
						auto Params = CStdInReaderParams::fs_Create
							(
								[&](EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
								{
									DMibLock(InputLock);
									Input += _Input;
								}
							)
						;
						if (_bExclusive)
							Params.m_Flags |= EStdInReaderFlag_Exclusive;
						return NMib::fg_Move(Params);
					}
				;

				{
					CStdInReader Reader0(fCreateParams());
					CStdInReader Reader1(fCreateParams());
				}
				auto fCreateNormal = [&]
					{
						CStdInReader Reader1(fCreateParams());
					}
				;
				auto fCreateExclusive = [&]
					{
						CStdInReader Reader1(fCreateParams(true));
					}
				;
				{
					DMibTestPath("Shared");
					CStdInReader Reader0(fCreateParams());
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateExclusive()));
					DMibTest(DMibExpr(TCThrowsException<>()) == DMibLExpr(fCreateNormal()));
				}
				{
					DMibTestPath("Exclusive");
					CStdInReader Reader0(fCreateParams(true));
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateExclusive()));
					DMibTest(DMibExpr(TCThrowsException<NMib::NException::CException>()) == DMibLExpr(fCreateNormal()));
				}
			};

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				DMibTestCategory("Process redirection")
				{
					DMibTestSuite("Level2")
					{
						NMib::NThread::CEvent Event;
						NMib::NThread::CMutual InputLock;
						NMib::NStr::CStr Input0;
						CStdInReaderParams Params0 = CStdInReaderParams::fs_Create
							(
								[&](EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
								{
									DMibLock(InputLock);
									Input0 += _Input;

									if (Input0.f_Find("\r") >= 0 || Input0.f_Find("\n") >= 0)
									{
										Input0 = Input0.f_Trim();
										Event.f_SetSignaled();
									}
								}
							)
						;

						CStdInReader Reader0(NMib::fg_Move(Params0));

						if (Event.f_WaitTimeout(10.0))
							DMibConOut("Timed out waiting for std input. Current input: {}", Input0);
						else
							DMibConOutRaw(Input0);
					};
				};
				DMibTestCategory("BlockingReadLine")
				{
					DMibTestSuite("Child")
					{
						CBlockingStdInReader Reader;
						NMib::NSys::fg_Thread_Sleep(1.0); // Give the pipe time to reach EOF before reading.

						NMib::NStr::CStr Output = NMib::NStr::CStr::CFormat("[{}]") << Reader.f_TryReadLine();
						try
						{
							while (true)
								Output += NMib::NStr::CStr::CFormat("[{}]") << Reader.f_ReadLine();
						}
						catch (NMib::NException::CException const &_Exception)
						{
							Output += NMib::NStr::CStr::CFormat("<{}>") << _Exception.f_GetErrorStr();
						}

						DMibConOutRaw(Output);
					};
				};
				DMibTestCategory("BlockingReadPrompt")
				{
					DMibTestSuite("Child")
					{
						CBlockingStdInReader Reader;
						NMib::NSys::fg_Thread_Sleep(1.0); // Let several answers accumulate in the reader's buffer.

						NMib::NStr::CStr Output = "Answers: ";
						for (umint iAnswer = 0; iAnswer < 5; ++iAnswer)
						{
							NMib::NStr::CStr Answer;
							try
							{
								if (!Reader.f_ReadPrompt({}, Answer))
									Answer = "Aborted";
							}
							catch (NMib::NException::CException const &_Exception)
							{
								Answer = _Exception.f_GetErrorStr();
							}
							Output += NMib::NStr::CStr::CFormat("[{}]") << Answer;
						}

						DMibConOutRaw(Output);
					};
				};
				DMibTestCategory("ActorReadPrompt")
				{
					DMibTestSuite("Child")
					{
						using namespace NMib;
						using namespace NMib::NConcurrency;

						EExecutionPriority Priorities[EPriority_Max] = {EExecutionPriority_Normal, EExecutionPriority_Normal, EExecutionPriority_Normal};
						CConcurrencyManager Manager(Priorities);
						auto Actor = Manager.f_ConstructActor(NMib::fg_Construct<CStdInActor>());

						NMib::NStr::CStr Output = "Answers: ";
						for (umint iAnswer = 0; iAnswer < 5; ++iAnswer)
						{
							NMib::NStr::CStr Answer;
							try
							{
								Answer = Actor(&CStdInActor::f_ReadPrompt, CStdInReaderPromptParams{}).f_CallSync(5.0);
							}
							catch (NMib::NException::CException const &_Exception)
							{
								Answer = _Exception.f_GetErrorStr();
							}
							Output += NMib::NStr::CStr::CFormat("[{}]") << Answer;
						}

						NMib::fg_Move(Actor).f_Destroy().f_CallSync();
						Manager.f_BlockOnDestroy();

						DMibConOutRaw(Output);
					};
				};
			}
			else
			{
				DMibTestSuite("Process redirection")
				{
					//--test "Malterlib/StdIn/*/Process redirection/Level2" --logger Null --filter-results ["All"] --process-recursive
					//--test Malterlib/StdIn* --filter-results ["All"]
					EExitResult Exited = EExitResult_None;
					uint32 ExitCode = 66;
					NMib::NThread::CMutual Lock;
					NMib::NStr::CStr StdOut;
					NMib::NProcess::CProcessLaunchParams Params = fs_GetLaunchParams("Level2");
					NMib::NProcess::CProcessLaunch *pLauncher = nullptr;

					NMib::NStr::CStr RandomString = NMib::NCryptography::fg_GetRandomUuidString() + NMib::NStr::CWStr(str_utf16("日本語"));

					NMib::NStorage::TCUniquePointer<NMib::NThread::CThreadObject> pThreadObject;

					Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							switch (_State.f_GetTypeID())
							{
							case NMib::NProcess::EProcessLaunchState_Exited:
								{
									NMib::fg_Volatile(Exited) = EExitResult_Exited;
									NMib::fg_Volatile(ExitCode) = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								}
								break;
							case NMib::NProcess::EProcessLaunchState_LaunchFailed:
								{
									NMib::fg_Volatile(Exited) = EExitResult_NotLaunched;
									DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
								}
								break;
							case NMib::NProcess::EProcessLaunchState_Launched:
								{
									pThreadObject = NMib::NThread::CThreadObject::fs_StartThread
										(
											[&](NMib::NThread::CThreadObject *_pThread) -> aint
											{
												NMib::NSys::fg_Thread_Sleep(0.5);
												{
													DMibLock(Lock);
													pLauncher->f_SendStdIn(RandomString);
													pLauncher->f_SendStdIn("\n");
												}

												return 0;
											}
											, "TestThread"
										)
									;
								}
								break;
							}
						}
					;

					Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
								StdOut += _Output;
							else
								DMibConErrOut("Unexpected output: {}\r\n", _Output);
						}
					;

					{
						Lock.f_Lock();
						NMib::NProcess::CProcessLaunch Launcher(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
						pLauncher = &Launcher;
						Lock.f_Unlock();
					}

					{
						DMibTestPath("Block on exit");
						DMibTest(DMibExpr(Exited) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(StdOut) == DMibExpr(RandomString));
						DMibTest(DMibExpr(ExitCode) == DMibExpr(0u));
					}
				};

				DMibTestSuite("BlockingReadLine")
				{
					auto Result = fs_RunChild(fg_TestGetCurrentPath(), "First\nSecond\r\nLast");

					DMibExpect(Result.m_StdErr, ==, "");
					DMibExpect(Result.m_StdOut, ==, "[First][Second][Last]<End of file>");
					DMibExpect(Result.m_ExitCode, ==, 0u);
				};
				for (NMib::NStr::CStr Reader : {"BlockingReadPrompt", "ActorReadPrompt"})
				{
					DMibTestSuite(Reader)
					{
						auto Result = fs_RunChild(fg_TestGetCurrentPath(), "First\nSecond\r\nÅttonde\n\nLast\n");

						DMibExpect(Result.m_StdOut.f_Extract(NMib::fg_Max(Result.m_StdOut.f_Find("Answers: "), 0)), ==, "Answers: [First][Second][Åttonde][][Last]");
						DMibExpect(Result.m_ExitCode, ==, 0u);
					};
				}
			}
		};
	}

	void CStdIn_Tests::f_DoTests()
	{
		f_TestStdIn();
	}

	DMibTestRegister(CStdIn_Tests, Malterlib::Process);
}
