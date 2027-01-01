// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Process/ProcessLaunch>
#include <Mib/Test/Test>
#include <Mib/Test/Exception>
#include <Mib/File/File>
#include <Mib/Encoding/Json>
#include <Mib/Cryptography/RandomID>
#include <Mib/Time/Stopwatch>
#include <Mib/Process/ProcessLaunchActor>
#include <Mib/Process/StdIn>
#include <Mib/Process/StdInActor>
#include <Mib/Concurrency/AsyncDestroy>
#include <Mib/Concurrency/ThreadSafeQueue>
#include <Mib/Core/OnScopeExitCatch>
#include <Mib/Stream/Streams/Vector>

#ifdef DPlatformFamily_Windows
#	include <Windows.h>
#else
#	include "../Source/Platform/Malterlib_Process_Platform_POSIX_ExitEvent.h"

#	include <sys/resource.h>
#	include <sys/stat.h>
#	include <sys/wait.h>
#	include <errno.h>
#	include <fcntl.h>
#	include <poll.h>
#	include <signal.h>
#	include <sys/syscall.h>
#	include <grp.h>
#	include <unistd.h>
#endif

#ifdef DPlatformFamily_macOS
#	include <mach/mach.h>
#	include <sys/event.h>

bool fg_MalterlibMallocOverride_Enabled();
#endif

namespace
{
	using namespace NMib;
	using namespace NMib::NTest;
	using namespace NMib::NTime;
	using namespace NMib::NProcess;
	using namespace NMib::NFile;
	using namespace NMib::NStr;
	using namespace NMib::NContainer;
	using namespace NMib::NCryptography;
	using namespace NMib::NEncoding;

	// The test controls when the queued callbacks run so it can observe the launch while output is pending.
	struct CDispatchedCalls
	{
		void f_Dispatch(NFunction::TCFunction<void ()> const &_fToDispatch);
		umint f_GetNumDispatched() const;
		bool f_WaitForDispatched(umint _nDispatched, fp64 _Timeout);
		bool f_Pop(NFunction::TCFunction<void ()> &o_fCall);
		void f_RunDispatched();
		bool f_RunUntil(NFunction::TCFunction<bool ()> const &_fDone, fp64 _Timeout);
		void f_Clear();

	private:
		NContainer::TCThreadSafeQueue<NFunction::TCFunction<void ()>> mp_Queue;
		NAtomic::TCAtomic<umint> mp_nDispatched = 0;
		NThread::CEvent mp_DispatchedEvent;
	};

	struct COutputPauses
	{
		bool f_WaitFor(umint _nPauses, fp64 _Timeout);

		NAtomic::TCAtomic<umint> m_nPauses = 0;
		NThread::CEvent m_PausedEvent;
	};

#ifndef DPlatformFamily_Windows
	// Each line signals the other process. Keep both ends open so either process can connect without waiting and a signal survives
	// until the reader arrives.
	struct CTestFifo
	{
		CTestFifo(CStr const &_Name);
		~CTestFifo();

		bool f_Signal();
		NStorage::TCOptional<CStr> f_ReadLine(fp64 _Timeout);

		CStr m_Path;

	private:
		int mp_FileDes = -1;
	};

	// Observe reaping even if a different parent adopted the process. On macOS, register the watch before exit. NOTE_REAP can
	// arrive before the kernel removes the process ID or group membership.
	struct CReapWatch
	{
		CReapWatch(umint _ProcessID);
		CReapWatch(CReapWatch const &_Other) = delete;
		~CReapWatch();

		CReapWatch &operator = (CReapWatch const &_Other) = delete;

		bool f_Wait(fp64 _Timeout);

	private:
		umint mp_ProcessID;
#	ifdef DPlatformFamily_macOS
		int mp_KQueue = -1;
#	endif
	};
#endif

	struct CProcessLaunchFeatures_Tests : public CTest
	{
		CProcessLaunchFeatures_Tests();

		static TCVector<CStr> fs_GetTestGroups();
		void f_TestProcessGroup(bool _bForceFork);
		static bool fs_WaitForProcessExit(umint _ProcessID);

		static void fs_RunOrphanedTreeProcess(TCVector<CStr> const &_RecursiveLaunchParams);
		void f_TestTerminateOrphanedTree(bool _bForceFork);
		void f_TestActorDestroyAfterExit();
		void f_TestActorStopAfterExit();
		static void fs_WriteMarkedOutput(CStr const &_Output, CStr const &_PassedFile, umint _nPassedBytes);
		void f_TestActorOutputFlowControl();
		void f_TestActorStdInWriteOutputBound();
		void f_TestActorTerminatePausedOutput();
		void f_TestDispatchedOutputFlowControl();
		void f_TestOutputHandledWhenDispatchReturns();
		void f_TestDispatchedStdInBeforeOutput();
		void f_TestActorUnfinishedLineBound();

#ifndef DPlatformFamily_Windows
		void f_TestCloseTreeHoldingOutput(bool _bForceFork);
		void f_TestMemoryStatistics();
		void f_TestOutputResumeWakeups();
		void f_TestPausedOutputAtExit();
		void f_TestReapWhileOutputPaused();
		void f_TestPipeThatPausedOutputReadsLast();
		void f_TestStopOncePerClose();
		void f_TestActorStopAfterReapWhileOutputPaused();
		void f_TestActorTerminateTreeAtReapWhileOutputPaused();
		void f_TestStopDuringStartup(bool _bForceFork);
		void f_TestSynchronousLaunchRunsBeforeClose(bool _bForceFork);
		void f_TestStopFromLaunchedCallback();
		void f_TestTerminatedTreeSurvivorOutput();
		void f_TestSignalClosedLaunch();
		void f_TestActorDestroyWithStdInHeldByEscapee();
		void f_TestExitCallbackClosesStdInHeldByEscapee();
#endif

#ifdef DPlatformFamily_Linux
		void f_TestForkedMemoryStatistics();
#endif

#ifdef DPlatformFamily_Windows
		void f_TestConsoleWithoutWindow();
#endif

		void f_TestRunAs();
		void f_TestPriority(bool _bForceFork);
		void f_TestStreamVersions();

#ifndef DPlatformFamily_Windows
		void f_TestLimits(bool _bForceFork);
#endif

#ifdef DPlatformFamily_macOS
		void f_TestInheritedExceptionPorts();
#endif

		void f_DoTests();
	};

	void CDispatchedCalls::f_Dispatch(NFunction::TCFunction<void ()> const &_fToDispatch)
	{
		mp_Queue.f_Push(_fToDispatch);
		++mp_nDispatched;
		mp_DispatchedEvent.f_SetSignaled();
	}

	umint CDispatchedCalls::f_GetNumDispatched() const
	{
		return mp_nDispatched.f_Load();
	}

	// The count includes calls that the test has already run.
	bool CDispatchedCalls::f_WaitForDispatched(umint _nDispatched, fp64 _Timeout)
	{
		CStopwatch Stopwatch(true);
		while (true)
		{
			mp_DispatchedEvent.f_ResetSignaled();
			if (mp_nDispatched.f_Load() >= _nDispatched)
				return true;

			fp64 Remaining = _Timeout - Stopwatch.f_GetTime();
			if (Remaining <= 0.0 || mp_DispatchedEvent.f_WaitTimeout(Remaining))
				return mp_nDispatched.f_Load() >= _nDispatched;
		}
	}

	bool CDispatchedCalls::f_Pop(NFunction::TCFunction<void ()> &o_fCall)
	{
		auto ToDispatch = mp_Queue.f_Pop();
		if (!ToDispatch)
			return false;

		o_fCall = fg_Move(*ToDispatch);
		return true;
	}

	void CDispatchedCalls::f_RunDispatched()
	{
		while (auto ToDispatch = mp_Queue.f_Pop())
			(*ToDispatch)();
	}

	// Check _fDone after draining all available calls and again if the wait for more calls times out.
	bool CDispatchedCalls::f_RunUntil(NFunction::TCFunction<bool ()> const &_fDone, fp64 _Timeout)
	{
		CStopwatch Stopwatch(true);
		while (true)
		{
			umint nDispatched = mp_nDispatched.f_Load();
			f_RunDispatched();
			if (_fDone())
				return true;

			if (!f_WaitForDispatched(nDispatched + 1, _Timeout - Stopwatch.f_GetTime()))
				return _fDone();
		}
	}

	void CDispatchedCalls::f_Clear()
	{
		mp_Queue.f_Clear();
	}

	bool COutputPauses::f_WaitFor(umint _nPauses, fp64 _Timeout)
	{
		CStopwatch Stopwatch(true);
		while (true)
		{
			m_PausedEvent.f_ResetSignaled();
			if (m_nPauses.f_Load() >= _nPauses)
				return true;

			fp64 Remaining = _Timeout - Stopwatch.f_GetTime();
			if (Remaining <= 0.0 || m_PausedEvent.f_WaitTimeout(Remaining))
				return m_nPauses.f_Load() >= _nPauses;
		}
	}

	NStorage::TCSharedPointer<COutputPauses> fg_CountOutputPauses(CProcessLaunchParams &o_Params)
	{
		NStorage::TCSharedPointer<COutputPauses> pPauses = fg_Construct();
		o_Params.m_fOnOutputPaused = [pPauses]
			{
				++pPauses->m_nPauses;
				pPauses->m_PausedEvent.f_SetSignaled();
			}
		;

		return pPauses;
	}

	NConcurrency::TCFuture<void> fg_FirstOutputPause(CProcessLaunchParams &o_Params)
	{
		NConcurrency::TCPromiseFuturePair<void> Paused;
		NStorage::TCSharedPointer<NAtomic::TCAtomic<bool>> pPaused = fg_Construct(false);
		o_Params.m_fOnOutputPaused = [pPaused, PausedPromise = fg_Move(Paused.m_Promise)]
			{
				if (!pPaused->f_Exchange(true))
					PausedPromise.f_SetResult();
			}
		;

		return fg_Move(Paused.m_Future);
	}

#ifndef DPlatformFamily_Windows
	// Include the test path in the filename so concurrent tests can reuse labels such as Exit.
	CTestFifo::CTestFifo(CStr const &_Name)
		: m_Path(CFile::fs_GetProgramDirectory() / ("TestProcess_{}_{}.fifo"_f << CFile::fs_MakeNiceFilename(fg_TestGetCurrentPath()) << _Name))
	{
		if (CFile::fs_FileExists(m_Path))
			CFile::fs_DeleteFile(m_Path);

		if (mkfifo(m_Path.f_GetStr(), 0600) != 0)
			DMibError("Failed to create named pipe {}: errno {}"_f << m_Path << errno);

		mp_FileDes = open(m_Path.f_GetStr(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (mp_FileDes == -1)
		{
			int ErrNo = errno;
			unlink(m_Path.f_GetStr());
			DMibError("Failed to open named pipe {}: errno {}"_f << m_Path << ErrNo);
		}
	}

	CTestFifo::~CTestFifo()
	{
		close(mp_FileDes);
		unlink(m_Path.f_GetStr());
	}

	bool CTestFifo::f_Signal()
	{
		return write(mp_FileDes, "\n", 1) == 1;
	}

	// Return an empty optional on timeout or a read error other than EAGAIN or EINTR. An empty line is a signal.
	NStorage::TCOptional<CStr> CTestFifo::f_ReadLine(fp64 _Timeout)
	{
		CStopwatch Stopwatch(true);
		CStr Line;
		while (true)
		{
			ch8 Character;
			ssize_t nRead = read(mp_FileDes, &Character, 1);
			if (nRead == 1)
			{
				if (Character == '\n')
					return Line;

				Line.f_AddChar(Character);
				continue;
			}

			if (nRead == -1 && errno != EAGAIN && errno != EINTR)
				return {};

			fp64 Remaining = _Timeout - Stopwatch.f_GetTime();
			if (Remaining <= 0.0)
				return {};

			pollfd ToPoll = {};
			ToPoll.fd = mp_FileDes;
			ToPoll.events = POLLIN;
			poll(&ToPoll, 1, int((Remaining * fp64(1000.0)).f_ToIntRound()) + 1);
		}
	}

	// Leave the exit status for the launch thread. ECHILD is also expected if that thread already reaped the child.
	// The launch thread stores the ID after the process has started, so output of the process can arrive before it.
	umint fg_WaitForProcessID(CProcessLaunch const &_Launch)
	{
		CStopwatch Stopwatch(true);
		while (pid_t(_Launch.f_GetProcessID()) <= 0 && Stopwatch.f_GetTime() < 30.0 * NTest::gc_TimeoutMultiplier)
			NSys::fg_Thread_Sleep(0.01f);

		return _Launch.f_GetProcessID();
	}

	bool fg_WaitForExitWithoutReaping(umint _ProcessID)
	{
		siginfo_t Info = {};
		while (waitid(P_PID, id_t(_ProcessID), &Info, WEXITED | WNOWAIT) != 0)
		{
			if (errno != EINTR)
				return errno == ECHILD;
		}

		return true;
	}

	CReapWatch::CReapWatch(umint _ProcessID)
		: mp_ProcessID(_ProcessID)
	{
#	ifdef DPlatformFamily_macOS
		mp_KQueue = kqueue();
		if (mp_KQueue == -1)
			DMibError("Failed to create a kqueue: errno {}"_f << errno);

		// Use NOTE_REAP despite its deprecation because NOTE_EXIT can fire while the child is still a zombie.
		struct kevent Event;
		DMibDeprecatedSuppressStart
		EV_SET(&Event, uintptr_t(mp_ProcessID), EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_REAP, 0, nullptr);
		DMibDeprecatedSuppressStop

		if (kevent(mp_KQueue, &Event, 1, nullptr, 0, nullptr) == -1)
		{
			int ErrNo = errno;
			close(mp_KQueue);
			DMibError("Failed to register for notification when process {} is reaped (errno {})"_f << mp_ProcessID << ErrNo);
		}
#	endif
	}

	CReapWatch::~CReapWatch()
	{
#	ifdef DPlatformFamily_macOS
		close(mp_KQueue);
#	endif
	}

	bool CReapWatch::f_Wait(fp64 _Timeout)
	{
		CStopwatch Stopwatch(true);
#	ifdef DPlatformFamily_macOS
		while (true)
		{
			fp64 Remaining = _Timeout - Stopwatch.f_GetTime();
			if (Remaining <= 0.0)
				return false;

			int64 RemainingNanoseconds = int64((Remaining * fp64(1'000'000'000.0)).f_ToIntRound()) + 1;
			timespec Timeout;
			Timeout.tv_sec = time_t(RemainingNanoseconds / 1'000'000'000);
			Timeout.tv_nsec = long(RemainingNanoseconds % 1'000'000'000);

			struct kevent Event;
			int nEvents = kevent(mp_KQueue, nullptr, 0, &Event, 1, &Timeout);
			if (nEvents > 0)
				break;

			if (nEvents == -1 && errno != EINTR)
				return false;
		}
#	endif
		// Wait until the process ID disappears. A signal check can still succeed for a zombie, and macOS reports the reaping shortly before.
		while (!(kill(pid_t(mp_ProcessID), 0) == -1 && errno == ESRCH))
		{
			if (Stopwatch.f_GetTime() >= _Timeout)
				return false;

			NSys::fg_Thread_Sleep(0.001f);
		}

		return true;
	}
#endif

	CProcessLaunchFeatures_Tests::CProcessLaunchFeatures_Tests()
	{
	}

	TCVector<CStr> CProcessLaunchFeatures_Tests::fs_GetTestGroups()
	{
		auto Groups = NMib::NTest::fg_TestGetCurrentGroups();

		TCVector<CStr> Params;

		if (!Groups.f_IsEmpty())
		{
			Params.f_Insert("--groups");

			CJsonSorted Json = EJsonType_Array;
			for (auto iGroup = Groups.f_GetIterator(); iGroup; ++iGroup)
				Json.f_Insert(iGroup.f_GetKey());
			Params.f_Insert(Json.f_ToString(nullptr));
		}

		return Params;
	}

	void CProcessLaunchFeatures_Tests::f_TestProcessGroup(bool _bForceFork)
	{
		DMibTestSuite("New Process Group")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
				DMibConOut("{}\n", NProcess::NPlatform::fg_Process_GetCurrentGroupUID());
			else
			{
				TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
				RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

				{
					DMibTestPath("With New Group");
					CProcessLaunchParams LaunchParams;
					LaunchParams.m_bForceFork = _bForceFork;
					LaunchParams.m_bCreateNewProcessGroup = true;

					umint ChildProcessGroup = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim().f_ToInt(umint(0));
					DMibExpect(ChildProcessGroup, !=, NProcess::NPlatform::fg_Process_GetCurrentGroupUID());
				}
				{
					DMibTestPath("Without New Group");
					CProcessLaunchParams LaunchParams;
					LaunchParams.m_bForceFork = _bForceFork;
					LaunchParams.m_bCreateNewProcessGroup = false;

					umint ChildProcessGroup = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim().f_ToInt(umint(0));
					DMibExpect(ChildProcessGroup, ==, NProcess::NPlatform::fg_Process_GetCurrentGroupUID());
				}
			}
		};
	}

	bool CProcessLaunchFeatures_Tests::fs_WaitForProcessExit(umint _ProcessID)
	{
		CStopwatch Stopwatch(true);
		while (NProcess::NPlatform::fg_Process_IsRunning(_ProcessID))
		{
			if (Stopwatch.f_GetTime() > 30.0)
				return false;
			NSys::fg_Thread_Sleep(0.05f);
		}

		return true;
	}

	// The launched process starts a grandchild that writes its ID to MibTestTreeIDFile and outlives the launched process,
	// which exits as soon as it has started it.
	void CProcessLaunchFeatures_Tests::fs_RunOrphanedTreeProcess(TCVector<CStr> const &_RecursiveLaunchParams)
	{
		CStr IDFile = fg_GetSys()->f_GetEnvironmentVariable("MibTestTreeIDFile");
		if (fg_GetSys()->f_GetEnvironmentVariable("MibTestTreeRole") == "Grandchild")
		{
			CFile::fs_WriteStringToFile(IDFile, fg_Format("{}", NProcess::NPlatform::fg_Process_GetCurrentUID()));
			// Sleeping well beyond the test timeouts makes the tests less likely to mistake a normal exit for tree termination.
			NSys::fg_Thread_Sleep(600.0f);
			return;
		}

		CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), _RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr);
		LaunchParams.m_bThreaded = true;
		LaunchParams.m_Environment["MibTestTreeRole"] = "Grandchild";
		LaunchParams.m_Environment["MibTestTreeIDFile"] = IDFile;

		CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_None);
	}

	void CProcessLaunchFeatures_Tests::f_TestTerminateOrphanedTree(bool _bForceFork)
	{
		DMibTestSuite("Terminate Orphaned Tree")
		{
			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				fs_RunOrphanedTreeProcess(RecursiveLaunchParams);
				return;
			}

			auto fTest = [&](CStr const &_Case, bool _bClose)
				{
					DMibTestPath(_Case);

					CStr IDFile = CFile::fs_GetProgramDirectory() / fg_Format("TerminateOrphanedTree_{}.txt", fg_RandomID());
					auto RemoveIDFile = g_OnScopeExit / [&]
						{
							if (CFile::fs_FileExists(IDFile))
								CFile::fs_DeleteFile(IDFile);
						}
					;

					CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
						(
							CFile::fs_GetProgramPath()
							, RecursiveLaunchParams
							, CFile::fs_GetCurrentDirectory()
							, nullptr
						)
					;
					LaunchParams.m_bThreaded = true;
					LaunchParams.m_bForceFork = _bForceFork;
					LaunchParams.m_bCreateNewProcessGroup = true;
					LaunchParams.m_Environment["MibTestTreeIDFile"] = IDFile;

					umint GrandchildID = 0;
					{
						CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

						CStopwatch Stopwatch(true);
						while (!GrandchildID && Stopwatch.f_GetTime() < 30.0)
						{
							if (CFile::fs_FileExists(IDFile))
								GrandchildID = CFile::fs_ReadStringFromFile(IDFile).f_Trim().f_ToInt(umint(0));
							NSys::fg_Thread_Sleep(0.05f);
						}
						DMibAssert(GrandchildID, !=, 0);

						DMibAssertTrue(fs_WaitForProcessExit(Launch.f_GetProcessID()));
						DMibExpectTrue(NProcess::NPlatform::fg_Process_IsRunning(GrandchildID));

						if (_bClose)
							NSys::fg_Thread_Sleep(1.0f); // Lets the launch thread finish with the process, so only the close is left to end the tree
						else
							Launch.f_TerminateProcessTree();
					}

					DMibExpectTrue(fs_WaitForProcessExit(GrandchildID));
				}
			;

			fTest("Terminate", false);
			fTest("Close", true);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorDestroyAfterExit()
	{
		DMibTestSuite("Actor Destroy After Exit") -> NConcurrency::TCFuture<void>
		{
			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				fs_RunOrphanedTreeProcess(RecursiveLaunchParams);
				co_return {};
			}

			CStr IDFile = CFile::fs_GetProgramDirectory() / fg_Format("ActorDestroyAfterExit_{}.txt", fg_RandomID());
			auto RemoveIDFile = g_OnScopeExit / [IDFile]
				{
					if (CFile::fs_FileExists(IDFile))
						CFile::fs_DeleteFile(IDFile);
				}
			;

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
			Launch.m_Params.m_bCreateNewProcessGroup = true;
			Launch.m_Params.m_Environment["MibTestTreeIDFile"] = IDFile;
			Launch.m_DestructFlags |= EProcessLaunchCloseFlag_TerminateProcessTree;

			NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
			Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

			co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the exit");

			umint GrandchildID = 0;
			CStopwatch Stopwatch(true);
			while (!GrandchildID && Stopwatch.f_GetTime() < 30.0)
			{
				if (CFile::fs_FileExists(IDFile))
					GrandchildID = CFile::fs_ReadStringFromFile(IDFile).f_Trim().f_ToInt(umint(0));
				else
					co_await NConcurrency::fg_Timeout(0.05);
			}
			DMibAssert(GrandchildID, !=, 0);
			DMibAssertTrue(NProcess::NPlatform::fg_Process_IsRunning(GrandchildID));

			co_await fg_Move(LaunchActor).f_Destroy().f_Timeout(30.0, "Timed out destroying the launch actor");

			Stopwatch.f_Start();
			bool bGrandchildRunning = NProcess::NPlatform::fg_Process_IsRunning(GrandchildID);
			while (bGrandchildRunning && Stopwatch.f_GetTime() < 30.0)
			{
				co_await NConcurrency::fg_Timeout(0.05);
				bGrandchildRunning = NProcess::NPlatform::fg_Process_IsRunning(GrandchildID);
			}

			DMibExpectFalse(bGrandchildRunning);

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorStopAfterExit()
	{
		DMibTestSuite("StdIn After Destroy") -> NConcurrency::TCFuture<void>
		{
			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			co_await fg_TempCopy(LaunchActor).f_Destroy();

			// A process can exit while its parent still writes to it.
			auto SendResult = co_await LaunchActor(&CProcessLaunchActor::f_SendStdIn, NStr::CStrIO("Text")).f_Wrap();
			DMibExpectFalse(SendResult);

			auto SendBinaryResult = co_await LaunchActor(&CProcessLaunchActor::f_SendStdInBinary, NContainer::CIOByteVector()).f_Wrap();
			DMibExpectFalse(SendBinaryResult);

			auto CloseResult = co_await LaunchActor(&CProcessLaunchActor::f_CloseStdIn).f_Wrap();
			DMibExpectFalse(CloseResult);

			co_return {};
		};

		DMibTestSuite("Actor Stop After Exit") -> NConcurrency::TCFuture<void>
		{
			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), {"--std-out-exit", "5"}, CFile::fs_GetCurrentDirectory(), nullptr));

			NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
			Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the exit");
			DMibExpect(ExitCode, ==, 5);

			uint32 TerminateExitCode = co_await LaunchActor(&CProcessLaunchActor::f_TerminateProcessTree).f_Timeout(30.0, "Timed out terminating after the exit");
			DMibExpect(TerminateExitCode, ==, 5);

			co_return {};
		};
	}

	// The marker lets the parent observe the child's progress independently of the output callbacks.
	void CProcessLaunchFeatures_Tests::fs_WriteMarkedOutput(CStr const &_Output, CStr const &_PassedFile, umint _nPassedBytes)
	{
		constexpr umint c_nChunkBytes = 64 * 1024;

		bool bPassed = false;
		for (umint iStart = 0; iStart < _Output.f_GetLen(); iStart += c_nChunkBytes)
		{
			DMibConOutRaw(_Output.f_Extract(iStart, c_nChunkBytes));
			if (!bPassed && iStart + c_nChunkBytes > _nPassedBytes)
			{
				CFile::fs_WriteStringToFile(_PassedFile, "");
				bPassed = true;
			}
		}
	}

	void CProcessLaunchFeatures_Tests::f_TestActorOutputFlowControl()
	{
		DMibTestSuite("Actor Output Flow Control") -> NConcurrency::TCFuture<void>
		{
			constexpr umint c_nLines = 16 * 1024;
			constexpr umint c_nLineBytes = 1024;
			constexpr umint c_MaxUnhandledBytes = 256 * 1024;
			// Place the marker beyond the combined capacity of the pipe, the unfinished line buffer and the pending callbacks, including the
			// read that crosses the limit.
			constexpr umint c_nPassedBytes = 4 * 1024 * 1024;

			CStr PassedFile = CFile::fs_GetProgramDirectory() / "TestProcess_ActorOutputFlowControl_Passed.txt";

			CStr LineFiller;
			for (umint iByte = 0; iByte < c_nLineBytes - 9; ++iByte)
				LineFiller += "x";

			auto fGetOutput = [&]
				{
					CStr Output;
					for (umint iLine = 0; iLine < c_nLines; ++iLine)
						Output += "{sj8,sf0}{}\n"_f << iLine << LineFiller;

					return Output;
				}
			;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				fs_WriteMarkedOutput(fGetOutput(), PassedFile, c_nPassedBytes);
				co_return {};
			}

			if (CFile::fs_FileExists(PassedFile))
				CFile::fs_DeleteFile(PassedFile);
			fg_TestAddCleanupPath(PassedFile);

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			// Block the consumer before launching the child so no output callback can complete until the test releases it.
			auto ConsumerCheckout = NConcurrency::fg_BlockingActor();
			NConcurrency::TCActor<NConcurrency::CBlockingActor> Consumer = ConsumerCheckout.f_Actor();
			NStorage::TCSharedPointer<NThread::CEvent> pReleaseConsumer = fg_Construct();
			NConcurrency::TCFuture<void> HoldConsumer = NConcurrency::g_Dispatch(Consumer) / [pReleaseConsumer]
				{
					pReleaseConsumer->f_Wait();
				}
			;
			auto ReleaseConsumer = g_OnScopeExit / [pReleaseConsumer]
				{
					pReleaseConsumer->f_SetSignaled();
				}
			;

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
			Launch.m_Params.m_MaxUnhandledOutputBytes = c_MaxUnhandledBytes;

			NStorage::TCSharedPointer<CStr> pReceived = fg_Construct();
			Launch.m_Params.m_fOnOutput = [pReceived](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						*pReceived += _Output;
				}
			;

			NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
			Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
				}
			;

			NConcurrency::TCFuture<void> OutputPaused = fg_FirstOutputPause(Launch.m_Params);

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), Consumer);

			co_await fg_Move(OutputPaused).f_Timeout(60.0, "Timed out waiting for output reads to pause");
			DMibExpectFalse(CFile::fs_FileExists(PassedFile));

			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out waiting for the output consumer to resume");

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the process exit notification");
			DMibExpect(ExitCode, ==, 0);
			DMibExpectTrue(CFile::fs_FileExists(PassedFile));

			// The consumer collects the output before resolving the exit promise, so the test can check the collected bytes here.
			CStr Expected = fGetOutput();
			DMibExpect(pReceived->f_GetLen(), ==, Expected.f_GetLen());
			DMibExpectTrue(*pReceived == Expected);

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorStdInWriteOutputBound()
	{
		DMibTestSuite("Actor StdIn Write Output Bound") -> NConcurrency::TCFuture<void>
		{
			constexpr umint c_nLines = 8 * 1024;
			constexpr umint c_nLineBytes = 1024;
			constexpr umint c_MaxUnhandledBytes = 256 * 1024;
			// Place the marker beyond the combined capacity of the pipe, the unfinished line buffer and the pending callbacks, including the
			// read that crosses the limit.
			constexpr umint c_nPassedBytes = 4 * 1024 * 1024;
			// The child reads this input after writing all its output.
			constexpr umint c_nInputBytes = 1024 * 1024;

			CStr PassedFile = CFile::fs_GetProgramDirectory() / "TestProcess_ActorStdInWriteOutputBound_Passed.txt";

			CStr LineFiller;
			for (umint iByte = 0; iByte < c_nLineBytes - 9; ++iByte)
				LineFiller += "x";

			auto fGetOutput = [&]
				{
					CStr Output;
					for (umint iLine = 0; iLine < c_nLines; ++iLine)
						Output += "{sj8,sf0}{}\n"_f << iLine << LineFiller;

					return Output;
				}
			;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
#ifndef DPlatformFamily_Windows
				// Wait for input before writing output. Leave stdin unread so a full pipe can block the sender.
				auto StdInCheckout = NConcurrency::fg_BlockingActor();
				bool bStdInReady = co_await
					(
						NConcurrency::g_Dispatch(StdInCheckout) / []() -> bool
						{
							pollfd StdIn = {};
							StdIn.fd = 0;
							StdIn.events = POLLIN;
							return poll(&StdIn, 1, 60 * 1000) == 1;
						}
					)
				;
				if (!bStdInReady)
					NSys::fg_TerminateProcess(97);
#endif

				fs_WriteMarkedOutput(fGetOutput(), PassedFile, c_nPassedBytes);

				NConcurrency::TCPromiseFuturePair<void> InputRead;
				NStorage::TCSharedPointer<NAtomic::TCAtomic<umint>> pInputBytes = fg_Construct(0);
				CStdInReaderParams Params = CStdInReaderParams::fs_Create
					(
						[pInputBytes, InputReadPromise = fg_Move(InputRead.m_Promise)](EStdInReaderOutputType _Type, CStr const &_Input)
						{
							umint nPreviousBytes = pInputBytes->f_FetchAdd(_Input.f_GetLen());
							if (nPreviousBytes < c_nInputBytes && nPreviousBytes + _Input.f_GetLen() >= c_nInputBytes)
								InputReadPromise.f_SetResult();
						}
					)
				;

				CStdInReader Reader(fg_Move(Params));

				// If the child cannot finish reading, exit to release the parent waiting in the write.
				auto InputReadResult = co_await fg_Move(InputRead.m_Future).f_Timeout(60.0, "Timed out reading stdin").f_Wrap();
				if (!InputReadResult)
					NSys::fg_TerminateProcess(98);

				co_return {};
			}

			if (CFile::fs_FileExists(PassedFile))
				CFile::fs_DeleteFile(PassedFile);
			fg_TestAddCleanupPath(PassedFile);

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			CStr Input;
			for (umint iByte = 0; iByte < c_nInputBytes; ++iByte)
				Input += "y";

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			// Block the consumer only after the launch callback has run. The test needs that callback before sending input.
			auto ConsumerCheckout = NConcurrency::fg_BlockingActor();
			NConcurrency::TCActor<NConcurrency::CBlockingActor> Consumer = ConsumerCheckout.f_Actor();
			NStorage::TCSharedPointer<NThread::CEvent> pReleaseConsumer = fg_Construct();
			auto ReleaseConsumer = g_OnScopeExit / [pReleaseConsumer]
				{
					pReleaseConsumer->f_SetSignaled();
				}
			;

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
			Launch.m_Params.m_MaxUnhandledOutputBytes = c_MaxUnhandledBytes;

			NStorage::TCSharedPointer<CStr> pReceived = fg_Construct();
			Launch.m_Params.m_fOnOutput = [pReceived](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						*pReceived += _Output;
				}
			;

			NConcurrency::TCPromiseFuturePair<void> LaunchedPromise;
			NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
			Launch.m_Params.m_fOnStateChange = [LaunchedPromise = fg_Move(LaunchedPromise.m_Promise), ExitedPromise = fg_Move(ExitedPromise.m_Promise)]
				(CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
						LaunchedPromise.f_SetResult();
					else if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
				}
			;

			NConcurrency::TCFuture<void> OutputPaused = fg_FirstOutputPause(Launch.m_Params);

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), Consumer);

			// Wait for the launch notification because the stdin pipe may be unavailable during startup.
			co_await fg_Move(LaunchedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the process to start");
			NConcurrency::TCFuture<void> HoldConsumer = NConcurrency::g_Dispatch(Consumer) / [pReleaseConsumer]
				{
					pReleaseConsumer->f_Wait();
				}
			;

			NConcurrency::TCFuture<void> SendStdIn = LaunchActor(&CProcessLaunchActor::f_SendStdIn, Input);

			// The actor writes stdin on another thread, so the byte limit must still apply while the write waits.
			co_await fg_Move(OutputPaused).f_Timeout(60.0, "Timed out waiting for output reads to pause");
			DMibExpectFalse(CFile::fs_FileExists(PassedFile));

			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out waiting for the output consumer to resume");

			co_await fg_Move(SendStdIn).f_Timeout(60.0, "Timed out writing to stdin");

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the process exit notification");
			DMibExpect(ExitCode, ==, 0);
			DMibExpectTrue(CFile::fs_FileExists(PassedFile));
			DMibExpect(pReceived->f_GetLen(), ==, fGetOutput().f_GetLen());

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorTerminatePausedOutput()
	{
		DMibTestSuite("Actor Terminate Paused Output") -> NConcurrency::TCFuture<void>
		{
			constexpr umint c_MaxUnhandledBytes = 256 * 1024;
			// One complete line exceeds the limit, so the first callback alone can hold reads paused.
			constexpr umint c_nLineBytes = 512 * 1024;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				CStr Line;
				for (umint iByte = 0; iByte < c_nLineBytes; ++iByte)
					Line += "x";
				Line += "\n";

				for (umint iLine = 0; iLine < 64; ++iLine)
					DMibConOutRaw(Line);

				co_return {};
			}

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			auto ConsumerCheckout = NConcurrency::fg_BlockingActor();
			NConcurrency::TCActor<NConcurrency::CBlockingActor> Consumer = ConsumerCheckout.f_Actor();
			NStorage::TCSharedPointer<NThread::CEvent> pReleaseConsumer = fg_Construct();
			auto ReleaseConsumer = g_OnScopeExit / [pReleaseConsumer]
				{
					pReleaseConsumer->f_SetSignaled();
				}
			;

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
			Launch.m_Params.m_MaxUnhandledOutputBytes = c_MaxUnhandledBytes;

			NConcurrency::TCPromiseFuturePair<void> CallbackStarted;
			NStorage::TCSharedPointer<NAtomic::TCAtomic<bool>> pCallbackStarted = fg_Construct(false);
			Launch.m_Params.m_fOnOutput = [pCallbackStarted, pReleaseConsumer, CallbackStarted = fg_Move(CallbackStarted.m_Promise)]
				(EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType != EProcessLaunchOutputType_StdOut || pCallbackStarted->f_Exchange(true))
						return;

					CallbackStarted.f_SetResult();
					pReleaseConsumer->f_Wait();
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), Consumer);

			co_await fg_Move(CallbackStarted.m_Future).f_Timeout(60.0, "Timed out waiting for the output callback");

			// Termination must report the exit while the first output callback is still blocked.
			auto TerminateResult = co_await LaunchActor(&CProcessLaunchActor::f_TerminateProcessTree)
				.f_Timeout(30.0, "Timed out terminating the process tree while the output callback was blocked")
				.f_Wrap()
			;
			DMibExpectTrue(TerminateResult);

			pReleaseConsumer->f_SetSignaled();

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestDispatchedOutputFlowControl()
	{
		DMibTestSuite("Dispatched Output Flow Control")
		{
			constexpr umint c_nChunkBytes = 64 * 1024;
			constexpr umint c_nOutputBytes = 64 * c_nChunkBytes;
			constexpr umint c_MaxUnhandledBytes = 64 * 1024;
			// The marker must lie beyond the pipe capacity and the queued output, including the read that crosses the limit.
			constexpr umint c_nPassedBytes = 1024 * 1024;

			CStr PassedFile = CFile::fs_GetProgramDirectory() / "TestProcess_DispatchedOutputFlowControl_Passed.txt";

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				CStr Output;
				for (umint iByte = 0; iByte < c_nOutputBytes; ++iByte)
					Output += "x";

				fs_WriteMarkedOutput(Output, PassedFile, c_nPassedBytes);
				return;
			}

			if (CFile::fs_FileExists(PassedFile))
				CFile::fs_DeleteFile(PassedFile);
			fg_TestAddCleanupPath(PassedFile);

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			// Leave the callbacks queued until the pause is observable.
			CDispatchedCalls Dispatched;
			NAtomic::TCAtomic<bool> bExited = false;
			umint nReceivedBytes = 0;

			CProcessLaunchParams Params = CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr);
			Params.m_bThreaded = true;
			Params.m_MaxUnhandledOutputBytes = c_MaxUnhandledBytes;
			Params.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;
			Params.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						nReceivedBytes += _Output.f_GetLen();
				}
			;
			Params.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						bExited = true;
				}
			;
			auto pOutputPauses = fg_CountOutputPauses(Params);

			// The dispatcher captures local variables by reference. Join the launch thread before those variables go out of scope.
			{
				CProcessLaunch Launch(Params, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 60.0));
				DMibExpectFalse(CFile::fs_FileExists(PassedFile));

				auto fExited = [&]
					{
						return bExited.f_Load();
					}
				;
				DMibExpectTrue(Dispatched.f_RunUntil(fExited, 60.0));
			}

			Dispatched.f_RunDispatched();
			DMibExpect(nReceivedBytes, ==, c_nOutputBytes);
			DMibExpectTrue(CFile::fs_FileExists(PassedFile));
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestOutputHandledWhenDispatchReturns()
	{
		DMibTestSuite("Output Handled When Dispatch Returns")
		{
			constexpr umint c_nChunkBytes = 64 * 1024;
			constexpr umint c_nOutputBytes = 16 * c_nChunkBytes;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				CStr Chunk;
				for (umint iByte = 0; iByte < c_nChunkBytes; ++iByte)
					Chunk += "x";

				for (umint nWritten = 0; nWritten < c_nOutputBytes; nWritten += c_nChunkBytes)
					DMibConOutRaw(Chunk);

				return;
			}

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			// Keep the previous callable alive until another arrives. A single read can exceed the limit, so waiting for the callable's
			// destruction to release its bytes would stall the reader.
			auto fTest = [&](CStr const &_Case, bool _bBinary)
				{
					DMibTestPath(_Case);

					CDispatchedCalls Dispatched;
					NAtomic::TCAtomic<bool> bExited = false;
					umint nReceivedBytes = 0;

					CProcessLaunchParams Params = CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr);
					Params.m_bThreaded = true;
					Params.m_MaxUnhandledOutputBytes = 1024;
					Params.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
						{
							Dispatched.f_Dispatch(_fToDispatch);
						}
					;
					if (_bBinary)
					{
						Params.m_fOnOutputBinary = [&](EProcessLaunchOutputType _OutputType, CIOByteVector const &_Output)
							{
								if (_OutputType == EProcessLaunchOutputType_StdOut)
									nReceivedBytes += _Output.f_GetLen();
							}
						;
					}
					else
					{
						Params.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
							{
								if (_OutputType == EProcessLaunchOutputType_StdOut)
									nReceivedBytes += _Output.f_GetLen();
							}
						;
					}
					Params.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
								bExited = true;
						}
					;

					// The dispatcher captures local variables by reference. Join the launch thread before those variables go out of scope.
					{
						CProcessLaunch Launch(Params, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

						NFunction::TCFunction<void ()> fLastDispatched;
						CStopwatch Stopwatch(true);
						while (!bExited.f_Load())
						{
							umint nDispatched = Dispatched.f_GetNumDispatched();
							while (Dispatched.f_Pop(fLastDispatched))
								fLastDispatched();

							if (bExited.f_Load() || !Dispatched.f_WaitForDispatched(nDispatched + 1, fp64(60.0) - Stopwatch.f_GetTime()))
								break;
						}
						DMibExpectTrue(bExited.f_Load());
					}

					Dispatched.f_RunDispatched();

					DMibExpect(nReceivedBytes, ==, c_nOutputBytes);
				}
			;

			fTest("Text", false);
			fTest("Binary", true);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestDispatchedStdInBeforeOutput()
	{
		DMibTestSuite("Dispatched StdIn Before Output")
		{
			// The launch callback sends input, and the child writes its output before reading stdin. If both pipes fill, the launch
			// must keep reading even when queued output exceeds the limit.
			constexpr umint c_nChunkBytes = 64 * 1024;
			constexpr umint c_nOutputBytes = 16 * c_nChunkBytes;
			constexpr umint c_nInputBytes = 16 * c_nChunkBytes;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				// If the two writes deadlock, the watchdog ends the child to release the parent's write.
				NThread::CEvent InputEvent;
				auto pWatchdog = NThread::CThreadObject::fs_StartThread
					(
						[&](NThread::CThreadObject *_pThread) -> aint
						{
							if (InputEvent.f_WaitTimeout(60.0))
								NSys::fg_TerminateProcess(98);
							return 0;
						}
						, "Stdin watchdog"
					)
				;

				CStr Chunk;
				for (umint iByte = 0; iByte < c_nChunkBytes; ++iByte)
					Chunk += "x";

				for (umint nWritten = 0; nWritten < c_nOutputBytes; nWritten += c_nChunkBytes)
					DMibConOutRaw(Chunk);

				NThread::CMutual Lock;
				umint nInput = 0;

				CStdInReaderParams Params = CStdInReaderParams::fs_Create
					(
						[&](EStdInReaderOutputType _Type, CStr const &_Input)
						{
							DMibLock(Lock);
							nInput += _Input.f_GetLen();
							if (nInput >= c_nInputBytes)
								InputEvent.f_SetSignaled();
						}
					)
				;

				CStdInReader Reader(fg_Move(Params));

				InputEvent.f_Wait();
				return;
			}

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			CStr Input;
			for (umint iByte = 0; iByte < c_nInputBytes; ++iByte)
				Input += "y";

			CDispatchedCalls Dispatched;
			NAtomic::TCAtomic<bool> bExited = false;
			uint32 ExitCode = 255;
			umint nReceivedBytes = 0;
			CStr OtherOutput;

			CProcessLaunchParams Params = CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr);
			Params.m_bThreaded = true;
			Params.m_MaxUnhandledOutputBytes = 64 * 1024;
			Params.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;
			Params.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						nReceivedBytes += _Output.f_GetLen();
					else
						OtherOutput += _Output;
				}
			;
			CProcessLaunch *pLaunch = nullptr;
			Params.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
					{
						if (pLaunch)
							pLaunch->f_SendStdIn(Input);
					}
					else if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
					{
						ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						bExited = true;
					}
				}
			;

			{
				CProcessLaunch Launch(Params, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);
				pLaunch = &Launch;

				auto fExited = [&]
					{
						return bExited.f_Load();
					}
				;
				Dispatched.f_RunUntil(fExited, 60.0);

				pLaunch = nullptr;
			}

			Dispatched.f_RunDispatched();

			DMibExpectTrue(bExited.f_Load());
			DMibExpect(ExitCode, ==, 0);
			DMibExpect(nReceivedBytes, ==, c_nOutputBytes);
			DMibExpect(OtherOutput, ==, "");
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorUnfinishedLineBound()
	{
		DMibTestSuite("Actor Unfinished Line Bound") -> NConcurrency::TCFuture<void>
		{
			// Fill the buffer exactly, then write only the first one, two or three bytes of the next character. Wait for the parent to
			// acknowledge the fragment before completing the character. This forces the read that crosses the limit to end inside a UTF-8
			// sequence.
			constexpr ch8 const *c_pLineCharacter = "\xF0\x9F\x98\x80";
			constexpr umint c_nLineCharacterBytes = 4;
			constexpr umint c_nSplitCharacters = 3;
			constexpr umint c_nLineBytes = (c_nSplitCharacters + 1) * CProcessLaunchActor::mc_MaxUnfinishedLineLength;
			static_assert(CProcessLaunchActor::mc_MaxUnfinishedLineLength % c_nLineCharacterBytes == 0);

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				CStr LimitCharacters;
				for (umint iByte = c_nLineCharacterBytes; iByte < CProcessLaunchActor::mc_MaxUnfinishedLineLength; iByte += c_nLineCharacterBytes)
					LimitCharacters += c_pLineCharacter;

				NConcurrency::TCActor<CStdInActor> StdInActor = fg_Construct();
				auto DestroyStdInActor = co_await NConcurrency::fg_AsyncDestroy(StdInActor);

				DMibConOutRaw(LimitCharacters + c_pLineCharacter);
				for (umint nSplitBytes = 1; nSplitBytes <= c_nSplitCharacters; ++nSplitBytes)
				{
					DMibConOutRaw(CStr(c_pLineCharacter, nSplitBytes));

					co_await StdInActor(&CStdInActor::f_ReadLine).f_Timeout(50.0, "Timed out waiting for the parent to acknowledge the output");

					DMibConOutRaw(CStr(c_pLineCharacter + nSplitBytes, c_nLineCharacterBytes - nSplitBytes) + LimitCharacters);
				}

				co_return {};
			}

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));

			struct CReceivedOutput
			{
				TCVector<umint> m_LineBytesPerOutput;
				umint m_nInvalidUTF8Outputs = 0;
				NConcurrency::TCFutureVector<void> m_Acknowledgements;
			};

			NStorage::TCSharedPointer<CReceivedOutput> pReceived = fg_Construct();
			Launch.m_Params.m_fOnOutput = [pReceived, LaunchActorWeak = LaunchActor.f_Weak()](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType != EProcessLaunchOutputType_StdOut)
						return;

					if (!fg_IsValidUTF8(_Output))
						++pReceived->m_nInvalidUTF8Outputs;

					// Only the repeated four-byte character contributes non-ASCII bytes.
					umint nLineBytes = 0;
					for (ch8 const *pChar = _Output.f_GetStr(); *pChar; ++pChar)
					{
						if (uch8(*pChar) > 0x7F)
							++nLineBytes;
					}

					if (!nLineBytes)
						return;

					pReceived->m_LineBytesPerOutput.f_Insert(nLineBytes);
					if (auto LaunchActor = LaunchActorWeak.f_Lock())
						LaunchActor(&CProcessLaunchActor::f_SendStdIn, CStrIO("\n")) > pReceived->m_Acknowledgements;
				}
			;

			NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
			Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the process exit notification");
			DMibExpect(ExitCode, ==, 0);
			co_await NConcurrency::fg_AllDone(pReceived->m_Acknowledgements);

			// The actor queues the last fragment before the exit notification.
			umint nTotalLineBytes = 0;
			umint nMaxLineBytesPerOutput = 0;
			for (umint nLineBytes : pReceived->m_LineBytesPerOutput)
			{
				nTotalLineBytes += nLineBytes;
				nMaxLineBytesPerOutput = fg_Max(nMaxLineBytesPerOutput, nLineBytes);
			}

			DMibExpect(nTotalLineBytes, ==, c_nLineBytes);
			DMibExpect(nMaxLineBytesPerOutput, <, 2 * CProcessLaunchActor::mc_MaxUnfinishedLineLength);
			DMibExpect(pReceived->m_LineBytesPerOutput.f_GetLen(), >, c_nSplitCharacters);
			DMibExpect(pReceived->m_nInvalidUTF8Outputs, ==, 0);

			co_return {};
		};
	}

#ifndef DPlatformFamily_Windows
	void CProcessLaunchFeatures_Tests::f_TestCloseTreeHoldingOutput(bool _bForceFork)
	{
		DMibTestSuite("Close Tree Holding Output")
		{
			CTestFifo WriteFifo("Write");
			CTestFifo ExitFifo("Exit");

			// The background process writes once after the shell exits to wake the launch thread so it can reap the shell. The background
			// process then holds the output pipe open and ignores SIGTERM.
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", "trap '' TERM; (read Line < \"$1\"; printf x; exec /bin/sleep 120) & read Line < \"$2\"; exit 0", "sh", WriteFifo.m_Path, ExitFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_bForceFork = _bForceFork;
			LaunchParams.m_bCreateNewProcessGroup = true;

			NAtomic::TCAtomic<umint> ProcessID = 0;
			NThread::CEvent LaunchedEvent;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
					{
						ProcessID = (umint)_State.f_Get<EProcessLaunchState_Launched>();
						LaunchedEvent.f_SetSignaled();
					}
				}
			;

			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				// Release the waiting processes even if an assertion fails.
				auto ReleaseShell = g_OnScopeExit / [&]
					{
						if (!ExitFifo.f_Signal() || !WriteFifo.f_Signal())
							DMibConErrOut("Failed to release a process waiting on a named pipe\n");
					}
				;

				DMibAssertFalse(LaunchedEvent.f_WaitTimeout(30.0));
				CReapWatch ReapWatch(ProcessID.f_Load());
				DMibExpectTrue(ExitFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID.f_Load()));
				DMibExpectTrue(WriteFifo.f_Signal());

				// Wait on the reap watch while the background process still holds the pipe open.
				DMibAssertTrue(ReapWatch.f_Wait(30.0));
				DMibAssertFalse(kill(pid_t(ProcessID.f_Load()), 0) == 0);
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestOutputResumeWakeups()
	{
		DMibTestSuite("Output Resume Wakeups")
		{
			// Run callbacks inline so each read over the one-byte limit makes the launch thread attempt its own wakeup. A full wakeup
			// pipe already has a wakeup pending.
			constexpr umint c_nOutputBytes = 512 * 1024 * 1024;
			CStr Script = "(read Line < \"$1\"; exec /usr/bin/head -c {} /dev/zero) & exit 0"_f << c_nOutputBytes;
			CTestFifo WriteFifo("Write");

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", WriteFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;
			LaunchParams.m_fDispatcher = [](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					_fToDispatch();
				}
			;

			// On timeout the test abandons ownership of the open launch. Its callbacks must keep their state alive.
			struct CState
			{
				NAtomic::TCAtomic<umint> m_nReceived = 0;
				NAtomic::TCAtomic<umint> m_ProcessID = 0;
				NThread::CEvent m_LaunchedEvent;
				NThread::CEvent m_ExitedEvent;
			};

			NStorage::TCSharedPointer<CState> pState = fg_Construct();
			LaunchParams.m_fOnOutputBinary = [pState](EProcessLaunchOutputType _OutputType, CIOByteVector const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						pState->m_nReceived.f_FetchAdd(_Output.f_GetLen());
				}
			;

			LaunchParams.m_fOnStateChange = [pState](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
					{
						pState->m_ProcessID = (umint)_State.f_Get<EProcessLaunchState_Launched>();
						pState->m_LaunchedEvent.f_SetSignaled();
					}
					else if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						pState->m_ExitedEvent.f_SetSignaled();
				}
			;

			NStorage::TCUniquePointer<CProcessLaunch> pLaunch = fg_Construct(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree);

			DMibAssertFalse(pState->m_LaunchedEvent.f_WaitTimeout(30.0));
			DMibAssertTrue(fg_WaitForExitWithoutReaping(pState->m_ProcessID.f_Load()));
			DMibExpectTrue(WriteFifo.f_Signal());

			bool bTimedOut = pState->m_ExitedEvent.f_WaitTimeout(120.0);
			if (bTimedOut)
			{
				// If the launch thread is blocked writing to its own wakeup pipe, closing the launch would hang the test before it could report
				// the timeout.
				pLaunch.f_Detach();
			}
			DMibAssertFalse(bTimedOut);

			pLaunch.f_Clear();
			DMibExpect(pState->m_nReceived.f_Load(), ==, c_nOutputBytes);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestPausedOutputAtExit()
	{
		DMibTestSuite("Paused Output At Exit")
		{
			CTestFifo WriteFifo("Write");
			CTestFifo ExitFifo("Exit");

			// After the shell exits, its child writes enough to pause reads and keeps both pipes open. Closing the empty pipes must wake the
			// launch even while the output callback is queued.
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", "(read Line < \"$1\"; printf xx; read Line < \"$2\") & exit 0", "sh", WriteFifo.m_Path, ExitFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;

			CDispatchedCalls Dispatched;
			LaunchParams.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;

			umint nReceived = 0;
			LaunchParams.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						nReceived += _Output.f_GetLen();
				}
			;

			NAtomic::TCAtomic<bool> bExited = false;
			NAtomic::TCAtomic<uint32> ExitCode = 255;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
					{
						ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						bExited = true;
					}
				}
			;

			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				// Release the orphan on failure because the launch has no separate process group to terminate.
				auto ReleaseBackground = g_OnScopeExit / [&]
					{
						if (!WriteFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to wake the background process through the named pipe\n");
					}
				;

				DMibAssertTrue(Dispatched.f_WaitForDispatched(1, 30.0));
				pid_t ProcessID = pid_t(Launch.f_GetProcessID());
				DMibAssert(ProcessID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID));
				DMibExpectTrue(WriteFifo.f_Signal());

				// The second queued call carries the two bytes that exceed the limit.
				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));

				// The exit notification must reach the queue before the test runs the output callback.
				DMibExpectTrue(ExitFifo.f_Signal());
				DMibAssertTrue(Dispatched.f_WaitForDispatched(3, 30.0));

				auto fExited = [&]
					{
						return bExited.f_Load();
					}
				;
				DMibExpectTrue(Dispatched.f_RunUntil(fExited, 30.0));
			}

			Dispatched.f_RunDispatched();
			DMibExpect(ExitCode.f_Load(), ==, 0);
			DMibExpect(nReceived, ==, 2);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestReapWhileOutputPaused()
	{
		DMibTestSuite("Reap While Output Paused")
		{
			CTestFifo ContinueFifo("Continue");

			// Pause reads before the shell writes to both pipes and exits. With unread bytes in each pipe, the launch needs another way to
			// detect exit.
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", "printf xx; read Line < \"$1\"; printf yy; printf zz >&2; exit 3", "sh", ContinueFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_bSeparateStdErr = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;

			CDispatchedCalls Dispatched;
			LaunchParams.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;

			CStr StdOut;
			CStr StdErr;
			LaunchParams.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						StdOut += _Output;
					else if (_OutputType == EProcessLaunchOutputType_StdErr)
						StdErr += _Output;
				}
			;

			NAtomic::TCAtomic<bool> bExited = false;
			NAtomic::TCAtomic<uint32> ExitCode = 255;
			umint nOutputBytesAtExit = 0;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
					{
						nOutputBytesAtExit = StdOut.f_GetLen() + StdErr.f_GetLen();
						ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						bExited = true;
					}
				}
			;

			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));

				pid_t ProcessID = pid_t(Launch.f_GetProcessID());
				DMibAssert(ProcessID, >, 0);
				CReapWatch ReapWatch((umint)ProcessID);
				DMibExpectTrue(ContinueFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID));

				// Check that the launch reaps the shell before the test runs any callbacks.
				DMibAssertTrue(ReapWatch.f_Wait(30.0));
				DMibAssertFalse(kill(ProcessID, 0) == 0);

				auto fExited = [&]
					{
						return bExited.f_Load();
					}
				;
				DMibExpectTrue(Dispatched.f_RunUntil(fExited, 30.0));
			}

			Dispatched.f_RunDispatched();
			DMibExpect(ExitCode.f_Load(), ==, 3);
			DMibExpect(StdOut, ==, "xxyy");
			DMibExpect(StdErr, ==, "zz");
			DMibExpect(nOutputBytesAtExit, ==, 6);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestPipeThatPausedOutputReadsLast()
	{
		DMibTestSuite("Pipe That Paused Output Reads Last")
		{
			CTestFifo ContinueFifo("Continue");
			CTestFifo WrittenFifo("Written");
			CTestFifo ExitFifo("Exit");

			// The first read empties stdout and triggers a pause. Write to both pipes before resuming. Reading stdout first again would put cc before bb.
			CStr Script = "printf aa; read Line < \"$1\"; printf bb >&2; printf cc; echo > \"$2\"; read Line < \"$3\"";
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", Script, "sh", ContinueFifo.m_Path, WrittenFifo.m_Path, ExitFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_bSeparateStdErr = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;

			CDispatchedCalls Dispatched;
			LaunchParams.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;

			CStr Output;
			LaunchParams.m_fOnOutput = [&](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut || _OutputType == EProcessLaunchOutputType_StdErr)
						Output += _Output;
				}
			;

			NAtomic::TCAtomic<bool> bExited = false;
			NAtomic::TCAtomic<uint32> ExitCode = 255;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
					{
						ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						bExited = true;
					}
				}
			;
			auto pOutputPauses = fg_CountOutputPauses(LaunchParams);

			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				auto ReleaseShell = g_OnScopeExit / [&]
					{
						if (!ContinueFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to wake the shell through the named pipe\n");
					}
				;

				// Wait for both the launch and output callbacks to be queued and for the reader to observe the pause.
				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));
				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 30.0));
				DMibExpectTrue(ContinueFifo.f_Signal());
				DMibAssertTrue(WrittenFifo.f_ReadLine(30.0));

				Dispatched.f_RunDispatched();
				DMibAssertTrue(Dispatched.f_WaitForDispatched(3, 30.0));
				Dispatched.f_RunDispatched();
				DMibExpect(Output.f_Left(4), ==, "aabb");

				DMibExpectTrue(ExitFifo.f_Signal());
				auto fExited = [&]
					{
						return bExited.f_Load();
					}
				;
				DMibExpectTrue(Dispatched.f_RunUntil(fExited, 30.0));
			}

			Dispatched.f_RunDispatched();
			DMibExpect(ExitCode.f_Load(), ==, 0);
			DMibExpect(Output, ==, "aabbcc");
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestStopOncePerClose()
	{
		DMibTestSuite("Stop Once Per Close")
		{
			constexpr umint c_nReadyBytes = 6;
			constexpr umint c_nOutputBytes = 4 * 1024 * 1024;
			CTestFifo StoppedFifo("Stopped");
			CTestFifo ExitFifo("Exit");

			// The shell returns the number of SIGTERM signals it handled. After the first signal, releasing the output byte count can
			// request more wakeups. The launch must send only one SIGTERM. The shell runs a trap only once the read has returned if the signal
			// arrives right before the read waits, so a background process ends the read again and again until the trap has run. It only opens
			// the FIFO for writing, so that it ends if the shell is gone.
			CStr Script = "exec 3<>\"$1\" 4<>\"$2\"; n=0; trap 'n=$((n + 1))' TERM; "
				"(exec 3>&- 4>&-; while /bin/sleep 0.1 && echo; do :; done) >\"$1\" 2>/dev/null & Wake=$!; echo ready; while [ $n = 0 ]; do read Line <&3; done; kill $Wake; "
				"/usr/bin/head -c {} /dev/zero; read Line <&4; exit $n"_f
				<< c_nOutputBytes
			;

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", Script, "sh", StoppedFifo.m_Path, ExitFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;
			LaunchParams.m_fDispatcher = [](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					_fToDispatch();
				}
			;

			NThread::CEvent ReadyEvent;
			umint nReceivedBytes = 0;
			bool bExitSignaled = false;
			LaunchParams.m_fOnOutputBinary = [&](EProcessLaunchOutputType _OutputType, CIOByteVector const &_Output)
				{
					if (_OutputType != EProcessLaunchOutputType_StdOut)
						return;

					umint nPreviousBytes = fg_Exchange(nReceivedBytes, nReceivedBytes + _Output.f_GetLen());
					if (nPreviousBytes == 0)
						ReadyEvent.f_SetSignaled();
					if (nPreviousBytes < c_nReadyBytes + c_nOutputBytes && nReceivedBytes >= c_nReadyBytes + c_nOutputBytes)
						bExitSignaled = ExitFifo.f_Signal();
				}
			;

			NAtomic::TCAtomic<bool> bExited = false;
			NAtomic::TCAtomic<uint32> ExitCode = 255;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
					{
						ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						bExited = true;
					}
				}
			;

			// The destructor sends the stop request and waits for the exit callback.
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_StopProcess | EProcessLaunchCloseFlag_BlockOnExit);
				DMibAssertFalse(ReadyEvent.f_WaitTimeout(30.0));
			}

			DMibExpectTrue(bExitSignaled);

			DMibExpectTrue(bExited.f_Load());
			DMibExpect(ExitCode.f_Load(), ==, 1);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorStopAfterReapWhileOutputPaused()
	{
		DMibTestSuite("Actor Stop After Reap While Output Paused") -> NConcurrency::TCFuture<void>
		{
			// The shell leaves unread stdout and a background process holding stderr open. Both cases release the background process
			// from its FIFO wait. The group-stop case waits on its reap watch and checks the group ID before requesting the stop.
			CStr Script = "echo $$ > \"$1\"; printf xxxx; read Line < \"$2\"; printf yyyy; (exec 1>&-; read Line < \"$3\") & echo $! > \"$1\"; exit 3";

			for (bool bGroup : {false, true})
			{
				DMibTestPath(bGroup ? "Group" : "Process");

				NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
				CTestFifo ContinueFifo("Continue");
				CTestFifo ExitFifo("Exit");

				NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
				auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

				auto ConsumerCheckout = NConcurrency::fg_BlockingActor();
				NConcurrency::TCActor<NConcurrency::CBlockingActor> Consumer = ConsumerCheckout.f_Actor();
				NStorage::TCSharedPointer<NThread::CEvent> pReleaseConsumer = fg_Construct();
				NConcurrency::TCFuture<void> HoldConsumer = NConcurrency::g_Dispatch(Consumer) / [pReleaseConsumer]
					{
						pReleaseConsumer->f_Wait();
					}
				;
				auto ReleaseConsumer = g_OnScopeExit / [pReleaseConsumer]
					{
						pReleaseConsumer->f_SetSignaled();
					}
				;

				CProcessLaunchActor::CLaunch Launch
					(
						CProcessLaunchParams::fs_LaunchExecutable
						(
							"/bin/sh"
							, {"-c", Script, "sh", pIDFifo->m_Path, ContinueFifo.m_Path, ExitFifo.m_Path}
							, CFile::fs_GetCurrentDirectory()
							, nullptr
						)
					)
				;
				Launch.m_bWholeLineOutput = false;
				Launch.m_Params.m_bSeparateStdErr = true;
				Launch.m_Params.m_bCreateNewProcessGroup = bGroup;
				Launch.m_Params.m_MaxUnhandledOutputBytes = 1;
				NConcurrency::TCFuture<void> OutputPaused = fg_FirstOutputPause(Launch.m_Params);

				NStorage::TCSharedPointer<CStr> pReceived = fg_Construct();
				Launch.m_Params.m_fOnOutput = [pReceived](EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
						if (_OutputType == EProcessLaunchOutputType_StdOut)
							*pReceived += _Output;
					}
				;

				NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
				Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
							ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
					}
				;

				auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), Consumer);

				// Release the waiting processes even if an assertion fails.
				auto ReleaseProcesses = g_OnScopeExit / [&]
					{
						if (!ContinueFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to release a process waiting on a named pipe\n");
					}
				;

				auto BlockingCheckout = NConcurrency::fg_BlockingActor();
				auto IDLine = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pIDFifo]
						{
							return pIDFifo->f_ReadLine(30.0);
						}
					)
				;
				DMibAssertTrue(IDLine);
				pid_t ProcessID = IDLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(ProcessID, >, 0);

				co_await fg_Move(OutputPaused).f_Timeout(30.0, "Timed out waiting for output reads to pause");
				NStorage::TCSharedPointer<CReapWatch> pReapWatch = fg_Construct(umint(ProcessID));
				DMibExpectTrue(ContinueFifo.f_Signal());

				bool bExited = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [ProcessID]
						{
							return fg_WaitForExitWithoutReaping(ProcessID);
						}
					)
				;
				DMibAssertTrue(bExited);

				auto BackgroundIDLine = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pIDFifo]
						{
							return pIDFifo->f_ReadLine(30.0);
						}
					)
				;
				DMibAssertTrue(BackgroundIDLine);
				pid_t BackgroundProcessID = BackgroundIDLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(BackgroundProcessID, >, 0);
				NStorage::TCSharedPointer<CReapWatch> pBackgroundReapWatch = fg_Construct(umint(BackgroundProcessID));
				DMibExpectTrue(ExitFifo.f_Signal());

				bool bReaped = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pReapWatch]
						{
							return pReapWatch->f_Wait(30.0);
						}
					)
				;
				DMibAssertTrue(bReaped);
				DMibAssertFalse(kill(ProcessID, 0) == 0);

				if (bGroup)
				{
					bool bBackgroundReaped = co_await
						(
							NConcurrency::g_Dispatch(BlockingCheckout) / [pBackgroundReapWatch]
							{
								return pBackgroundReapWatch->f_Wait(30.0);
							}
						)
					;
					DMibAssertTrue(bBackgroundReaped);
					DMibAssertFalse(kill(-ProcessID, 0) == 0);
				}

				// The stop must wait for the original exit status. A later signal must leave the reaped process ID alone.
				NConcurrency::TCFuture<uint32> StopFuture = LaunchActor(bGroup ? &CProcessLaunchActor::f_StopProcessGroup : &CProcessLaunchActor::f_StopProcess);
				auto SignalResult = co_await LaunchActor(&CProcessLaunchActor::f_Signal, int32(SIGTERM)).f_Timeout(30.0, "Timed out waiting for the signal request to complete").f_Wrap();
				DMibExpectTrue(SignalResult);

				pReleaseConsumer->f_SetSignaled();
				co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out waiting for the output consumer to resume");

				auto StopResult = co_await fg_Move(StopFuture).f_Timeout(30.0, "Timed out waiting for the stop request to complete").f_Wrap();
				DMibAssertTrue(StopResult);
				DMibExpect(*StopResult, ==, 3);

				uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the process exit notification");
				DMibExpect(ExitCode, ==, 3);
				DMibExpect(*pReceived, ==, "xxxxyyyy");
			}

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorTerminateTreeAtReapWhileOutputPaused()
	{
		DMibTestSuite("Actor Terminate Tree At Reap While Output Paused") -> NConcurrency::TCFuture<void>
		{
			NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
			CTestFifo ContinueFifo("Continue");

			// Leave unread bytes in both pipes. Request termination after the shell exits, while the launch thread may still be reaping it.
			CStr Script = "echo $$ > \"$1\"; printf xxxx; read Line < \"$2\"; printf yyyy; printf zzzz >&2; exit 3";

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			auto ConsumerCheckout = NConcurrency::fg_BlockingActor();
			NConcurrency::TCActor<NConcurrency::CBlockingActor> Consumer = ConsumerCheckout.f_Actor();
			NStorage::TCSharedPointer<NThread::CEvent> pReleaseConsumer = fg_Construct();
			NConcurrency::TCFuture<void> HoldConsumer = NConcurrency::g_Dispatch(Consumer) / [pReleaseConsumer]
				{
					pReleaseConsumer->f_Wait();
				}
			;
			auto ReleaseConsumer = g_OnScopeExit / [pReleaseConsumer]
				{
					pReleaseConsumer->f_SetSignaled();
				}
			;

			CProcessLaunchActor::CLaunch Launch
				(
					CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", pIDFifo->m_Path, ContinueFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr)
				)
			;
			Launch.m_bWholeLineOutput = false;
			Launch.m_Params.m_bSeparateStdErr = true;
			Launch.m_Params.m_MaxUnhandledOutputBytes = 1;
			NConcurrency::TCFuture<void> OutputPaused = fg_FirstOutputPause(Launch.m_Params);

			NStorage::TCSharedPointer<CStr> pStdOut = fg_Construct();
			NStorage::TCSharedPointer<CStr> pStdErr = fg_Construct();
			Launch.m_Params.m_fOnOutput = [pStdOut, pStdErr](EProcessLaunchOutputType _OutputType, CStr const &_Output)
				{
					if (_OutputType == EProcessLaunchOutputType_StdOut)
						*pStdOut += _Output;
					else if (_OutputType == EProcessLaunchOutputType_StdErr)
						*pStdErr += _Output;
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), Consumer);

			auto ReleaseShell = g_OnScopeExit / [&]
				{
					if (!ContinueFifo.f_Signal())
						DMibConErrOut("Failed to wake the shell through the named pipe\n");
				}
			;

			auto BlockingCheckout = NConcurrency::fg_BlockingActor();
			auto IDLine = co_await
				(
					NConcurrency::g_Dispatch(BlockingCheckout) / [pIDFifo]
					{
						return pIDFifo->f_ReadLine(30.0);
					}
				)
			;
			DMibAssertTrue(IDLine);
			pid_t ProcessID = IDLine->f_Trim().f_ToInt(pid_t(0));
			DMibAssert(ProcessID, >, 0);

			co_await fg_Move(OutputPaused).f_Timeout(30.0, "Timed out waiting for output reads to pause");
			DMibExpectTrue(ContinueFifo.f_Signal());

			// Wait for the shell to exit with status 3 so SIGKILL cannot change the expected result.
			bool bExited = co_await
				(
					NConcurrency::g_Dispatch(BlockingCheckout) / [ProcessID]
					{
						return fg_WaitForExitWithoutReaping(ProcessID);
					}
				)
			;
			DMibAssertTrue(bExited);

			auto TerminateResult = co_await LaunchActor(&CProcessLaunchActor::f_TerminateProcessTree).f_Timeout(30.0, "Timed out terminating the process tree").f_Wrap();
			DMibAssertTrue(TerminateResult);
			DMibExpect(*TerminateResult, ==, 3);

			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out waiting for the output consumer to resume");

			// A subsequent call on the same actor completes only after the queued output callbacks have run.
			co_await
				(
					NConcurrency::g_Dispatch(Consumer) / []
					{
					}
				)
				.f_Timeout(30.0, "Timed out waiting for the output callbacks")
			;
			DMibExpect(*pStdOut, ==, "xxxxyyyy");
			DMibExpect(*pStdErr, ==, "zzzz");

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestStopDuringStartup(bool _bForceFork)
	{
		DMibTestSuite("Stop During Startup")
		{
			// A forked child can catch SIGTERM with the native handler installed for this registration and go on to start sleep.
			// Repeat the stop to exercise different startup timings.
			auto CatchStops = NSys::fg_System_RegisterForSignal
				(
					SIGTERM
					, []
					{
					}
				)
			;

			auto fTest = [&](CStr const &_Case, bool _bGroup)
				{
					DMibTestPath(_Case);

					umint nStopped = 0;
					for (; nStopped < 20; ++nStopped)
					{
						CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sleep", {"60"}, CFile::fs_GetCurrentDirectory(), nullptr);
						LaunchParams.m_bThreaded = true;
						LaunchParams.m_bForceFork = _bForceFork;
						LaunchParams.m_bCreateNewProcessGroup = _bGroup;

						NThread::CEvent ExitedEvent;
						LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
							{
								if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
									ExitedEvent.f_SetSignaled();
							}
						;

						CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);
						if (_bGroup)
							Launch.f_StopProcessGroup();
						else
							Launch.f_StopProcess();

						if (ExitedEvent.f_WaitTimeout(30.0))
							break;
					}

					DMibExpect(nStopped, ==, 20);
				}
			;

			fTest("Process", false);
			fTest("Group", true);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestSynchronousLaunchRunsBeforeClose(bool _bForceFork)
	{
		DMibTestSuite("Synchronous Launch Runs Before Close")
		{
			CTestFifo ReadyFifo("Ready");

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", "echo > \"$1\"; exec /bin/sleep 60", "sh", ReadyFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = false;
			LaunchParams.m_bForceFork = _bForceFork;

			// The inline launch callback must let the child report readiness before the launch loop applies the close flags.
			bool bReady = false;
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() != EProcessLaunchState_Launched)
						return;

					bReady = !!ReadyFifo.f_ReadLine(20.0);
				}
			;

			CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_BlockOnExit);
			Launch.f_Start();

			DMibExpectTrue(bReady);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestStopFromLaunchedCallback()
	{
		DMibTestSuite("Stop From Launched Callback")
		{
			CTestFifo ReadyFifo("Ready");
			CTestFifo StoppedFifo("Stopped");

			// The shell reports readiness after installing its trap and acknowledges SIGTERM from inside the trap.
			CStr Script = "trap 'kill $! 2>/dev/null; echo > \"$2\"; exit 0' TERM; echo > \"$1\"; /bin/sleep 60 </dev/null >/dev/null 2>&1 & wait $!";
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", Script, "sh", ReadyFifo.m_Path, StoppedFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;

			NThread::CMutual Lock;
			CProcessLaunch *pLaunch = nullptr;
			bool bStopHandled = false;
			CStr StopError;
			NThread::CEvent ExitedEvent;

			// The launch thread runs this callback. Deferring the signal until the callback returns would make the callback wait for itself.
			LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Exited || _State.f_GetTypeID() == EProcessLaunchState_LaunchFailed)
					{
						ExitedEvent.f_SetSignaled();
						return;
					}

					DMibLock(Lock);
					if (!ReadyFifo.f_ReadLine(20.0))
						return;

					try
					{
						pLaunch->f_StopProcess();
					}
					catch (NException::CException const &_Exception)
					{
						StopError = _Exception.f_GetErrorStr();
						return;
					}

					bStopHandled = !!StoppedFifo.f_ReadLine(20.0);
				}
			;

			{
				NStorage::TCUniquePointer<CProcessLaunch> pOwnedLaunch;
				{
					DMibLock(Lock);
					pOwnedLaunch = fg_Construct(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);
					pLaunch = pOwnedLaunch.f_Get();
				}

				DMibExpectFalse(ExitedEvent.f_WaitTimeout(60.0));
			}

			DMibLock(Lock);
			DMibExpect(StopError, ==, "");
			DMibExpectTrue(bStopHandled);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestTerminatedTreeSurvivorOutput()
	{
		DMibTestSuite("Terminated Tree Survivor Output")
		{
			CTestFifo IDFifo("ID");

			// Once the shell exits, the launch has neither a parent link nor a separate process group to locate the writer.
			constexpr umint c_nWriterBytes = 256 * 1024 * 1024;
			CStr Script = "/bin/sh -c 'echo $$ > \"$1\"; exec /usr/bin/head -c {} /dev/zero' sh \"$1\" & exit 0"_f << c_nWriterBytes;

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", IDFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;

			// Keep callbacks queued until the writer exits. The byte total includes output read during the final drain.
			umint nReceivedBytes = 0;
			CDispatchedCalls Dispatched;
			LaunchParams.m_fDispatcher = [&](NFunction::TCFunction<void ()> const &_fToDispatch)
				{
					Dispatched.f_Dispatch(_fToDispatch);
				}
			;
			LaunchParams.m_fOnOutputBinary = [&](EProcessLaunchOutputType _OutputType, CIOByteVector const &_Output)
				{
					nReceivedBytes += _Output.f_GetLen();
				}
			;
			auto pOutputPauses = fg_CountOutputPauses(LaunchParams);

			pid_t WriterID = 0;
			auto KillWriter = g_OnScopeExit / [&]
				{
					if (WriterID > 0)
						kill(WriterID, SIGKILL);
				}
			;

			// The dispatcher captures local variables by reference. Join the launch thread before those variables go out of scope.
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				auto WriterLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(WriterLine);
				WriterID = WriterLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(WriterID, >, 0);
				CReapWatch WriterReapWatch(WriterID);
				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 30.0));
				DMibAssertTrue(fg_WaitForExitWithoutReaping(fg_WaitForProcessID(Launch)));

				Launch.f_TerminateProcessTree();

				// Closing the read end can stop the writer immediately. Leave the callbacks queued until the reap watch returns so they
				// cannot resume reads.
				DMibAssertTrue(WriterReapWatch.f_Wait(30.0));
				WriterID = 0;
				Dispatched.f_RunDispatched();
				// The launch reads what the pipe holds, and some versions of head enlarge the pipe to a megabyte.
				DMibExpect(nReceivedBytes, <=, 2 * 1024 * 1024);
			}

			Dispatched.f_Clear();
		};

		DMibTestSuite("Exit Event")
		{
			{
				DMibTestPath("Child");
				pid_t ChildID = fork();
				if (ChildID == 0)
				{
					while (true)
						pause();
				}
				DMibAssert(ChildID, >, 0);

				auto ReapChild = g_OnScopeExit / [&]
					{
						kill(ChildID, SIGKILL);
						while (waitpid(ChildID, nullptr, 0) == -1 && errno == EINTR)
							;
					}
				;

				bool bSupported = true;
#	ifdef DPlatformFamily_Linux
				// Probe pidfd_open directly because the running kernel or container may disallow it even if the headers define it.
				constexpr long c_PidFDOpen = 434;
				int ProbeFile = int(syscall(c_PidFDOpen, getpid(), 0));
				bSupported = ProbeFile != -1;
				if (bSupported)
					close(ProbeFile);
#	endif
				if (bSupported)
				{
					NProcess::NPlatform::CProcessExitEvent ExitEvent(ChildID);
					DMibAssert(ExitEvent.f_GetFileDescriptor(), !=, -1);

					pollfd ToPoll = {ExitEvent.f_GetFileDescriptor(), POLLIN, 0};
					DMibExpect(poll(&ToPoll, 1, 0), ==, 0);

					DMibAssert(kill(ChildID, SIGKILL), ==, 0);
					DMibExpect(poll(&ToPoll, 1, 30000), ==, 1);
				}
			}
			{
				// Use the parent as a known non-child. The launch must never wait for such a process to exit.
				DMibTestPath("Other Process");
				NProcess::NPlatform::CProcessExitEvent ExitEvent(getppid());
				DMibExpect(ExitEvent.f_GetFileDescriptor(), ==, -1);
			}
		};

		DMibTestSuite("Terminated Tree Escapee Holding Output")
		{
			CTestFifo IDFifo("ID");

			// The orphan inherits the output pipe but never writes to it. Without a separate process group, the launch cannot locate the
			// orphan after the shell exits.
			CStr Script = "/bin/sh -c 'echo $$ > \"$1\"; exec /bin/sleep 600' sh \"$1\" & exit 0";

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", IDFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0)
						kill(EscapeeID, SIGKILL);
				}
			;

			// The destructor only waits. The explicit termination must let the launch finish while the orphan is still alive.
			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(fg_WaitForProcessID(Launch)));

				Launch.f_TerminateProcessTree();
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
			DMibExpectTrue(NProcess::NPlatform::fg_Process_IsRunning(EscapeeID));
		};

		DMibTestSuite("Close Terminating Tree With Escapee Holding Output")
		{
			CTestFifo IDFifo("ID");
			CTestFifo OrphanedFifo("Orphaned");

			// The subshell leaves an orphan holding the output pipe. Wait for the shell to confirm that the subshell has exited before closing
			// the launch. Otherwise tree termination could still find the sleeper through its parent.
			CStr Script = "( /bin/sh -c 'echo $$ > \"$1\"; exec /bin/sleep 600' sh \"$1\" & ); echo > \"$2\"; exec /bin/sleep 600";

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", Script, "sh", IDFifo.m_Path, OrphanedFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0)
						kill(EscapeeID, SIGKILL);
				}
			;

			// The silent orphan keeps the pipe open, so the launch must detect the launched process's exit independently of EOF.
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);
				DMibAssertTrue(OrphanedFifo.f_ReadLine(30.0));
			}

			DMibExpectTrue(NProcess::NPlatform::fg_Process_IsRunning(EscapeeID));
		};

		DMibTestSuite("Terminated Tree Escapee Writing Output")
		{
			CTestFifo IDFifo("ID");

			// The orphan keeps writing after the shell exits. A reader that waits for EOF could run indefinitely.
			CStr Script = "/bin/sh -c 'echo $$ > \"$1\"; exec /usr/bin/yes' sh \"$1\" & exit 0";

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", IDFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0 && NProcess::NPlatform::fg_Process_IsRunning(EscapeeID))
						kill(EscapeeID, SIGKILL);
				}
			;

			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(fg_WaitForProcessID(Launch)));

				Launch.f_TerminateProcessTree();
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
		};

		DMibTestSuite("Sandboxed Close After The Process Was Reaped")
		{
			CTestFifo IDFifo("ID");
			CTestFifo ExitFifo("Exit");

			// The background process stays in the launch's process group and holds the output pipe open after the shell exits.
			CStr Script = "/bin/sh -c 'echo $$ > \"$1\"; exec /bin/sleep 600' sh \"$1\" & read Line < \"$2\"; exit 0";

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", Script, "sh", IDFifo.m_Path, ExitFifo.m_Path}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_bSandboxed = true;
			LaunchParams.m_bCreateNewProcessGroup = true;

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0 && NProcess::NPlatform::fg_Process_IsRunning(EscapeeID))
						kill(EscapeeID, SIGKILL);
				}
			;

			NStorage::TCOptional<CReapWatch> EscapeeReapWatch;

			// In a sandbox, a close with TerminateProcess also requests tree termination. The separate group lets it reach the surviving child.
			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);

				EscapeeReapWatch = fg_Construct(umint(EscapeeID));

				// Let the shell exit before close wakes the launch thread. The thread checks wait4 before processing the close request.
				DMibAssertTrue(ExitFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(fg_WaitForProcessID(Launch)));
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);

			DMibExpectTrue(EscapeeReapWatch->f_Wait(30.0));
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestSignalClosedLaunch()
	{
		DMibTestSuite("Signal Closed Launch")
		{
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", "exit 0"}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;

			CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);
			Launch.f_Close(EProcessLaunchCloseFlag_BlockOnExit);
			DMibExpectExceptionType(Launch.f_Signal(SIGTERM), NException::CException);
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestActorDestroyWithStdInHeldByEscapee()
	{
		DMibTestSuite("Actor Destroy With StdIn Held By Escapee") -> NConcurrency::TCFuture<void>
		{
			NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
			NStorage::TCSharedPointer<CTestFifo> pOrphanedFifo = fg_Construct("Orphaned");

			// The subshell leaves an orphan with a copy of stdin. The orphan reports its ID after reading one byte, then stops reading. Wait
			// for both that ID and the subshell's exit so the write is in progress and tree termination cannot reach the orphan.
			CStr Script =
				"exec 3<&0\n"
				"( /bin/sh -c 'dd bs=1 count=1 of=/dev/null 2>/dev/null; echo $$ > \"$1\"; exec /bin/sleep 600' sh \"$1\" <&3 >/dev/null 2>&1 3<&- & )\n"
				"exec 3<&-\n"
				"echo > \"$2\"\n"
				"exec /bin/sleep 600\n"
			;

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();

			CProcessLaunchActor::CLaunch Launch
				(
					CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", pIDFifo->m_Path, pOrphanedFifo->m_Path}, CFile::fs_GetCurrentDirectory(), nullptr)
				)
			;
			Launch.m_DestructFlags |= EProcessLaunchCloseFlag_TerminateProcessTree;

			NConcurrency::TCPromiseFuturePair<void> LaunchedPromise;
			Launch.m_Params.m_fOnStateChange = [LaunchedPromise = fg_Move(LaunchedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
						LaunchedPromise.f_SetResult();
				}
			;

			auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

			// Wait for the launch notification because the stdin pipe may be unavailable during startup.
			co_await fg_Move(LaunchedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the process to start");

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0)
						kill(EscapeeID, SIGKILL);
				}
			;

			// Fill the pipe so the sender has to wait for the orphan to read again.
			CIOByteVector Input;
			Input.f_SetLen(16 * 1024 * 1024);
			NConcurrency::TCFuture<void> SendResult = LaunchActor(&CProcessLaunchActor::f_SendStdInBinary, fg_Move(Input));

			auto BlockingCheckout = NConcurrency::fg_BlockingActor();
			auto IDLine = co_await
				(
					NConcurrency::g_Dispatch(BlockingCheckout) / [pIDFifo]
					{
						return pIDFifo->f_ReadLine(30.0);
					}
				)
			;
			DMibAssertTrue(IDLine);
			EscapeeID = IDLine->f_Trim().f_ToInt(pid_t(0));
			DMibAssert(EscapeeID, >, 0);

			bool bOrphaned = co_await
				(
					NConcurrency::g_Dispatch(BlockingCheckout) / [pOrphanedFifo]
					{
						return !!pOrphanedFifo->f_ReadLine(30.0);
					}
				)
			;
			DMibAssertTrue(bOrphaned);

			// Destroying the actor must release the blocked sender even though the orphan keeps stdin open.
			co_await fg_Move(LaunchActor).f_Destroy().f_Timeout(60.0, "Timed out destroying the launch actor");
			co_await fg_Move(SendResult).f_Timeout(60.0, "Timed out waiting for the stdin write");

			DMibExpectTrue(NProcess::NPlatform::fg_Process_IsRunning(EscapeeID));

			co_return {};
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestExitCallbackClosesStdInHeldByEscapee()
	{
		DMibTestSuite("Exit Callback Closes StdIn Held By Escapee") -> NConcurrency::TCFuture<void>
		{
			// A signal that kills the child triggers a general error callback on the launch thread before the exit callback. Either callback
			// may close stdin.
			for (umint iCase = 0; iCase < 2; ++iCase)
			{
				bool bSignal = iCase == 1;
				DMibTestPath(bSignal ? "Signal Output Callback" : "Exit Callback");

				NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
				NStorage::TCSharedPointer<CTestFifo> pOrphanedFifo = fg_Construct("Orphaned");
				NStorage::TCSharedPointer<CTestFifo> pExitFifo = fg_Construct("Exit");

				// The orphan reports its ID after reading one byte from stdin, then sleeps with the pipe open. The parent can now let the shell
				// exit while the write is still waiting for room.
				CStr Script = CStr
					(
						"exec 3<&0\n"
						"( /bin/sh -c 'dd bs=1 count=1 of=/dev/null 2>/dev/null; echo $$ > \"$1\"; exec /bin/sleep 600' sh \"$1\" <&3 >/dev/null 2>&1 3<&- & )\n"
						"exec 3<&-\n"
						"echo > \"$2\"\n"
						"read Line < \"$3\"\n"
					)
					+ (bSignal ? "kill -KILL $$\n" : "exit 0\n")
				;

				CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
					(
						"/bin/sh"
						, {"-c", Script, "sh", pIDFifo->m_Path, pOrphanedFifo->m_Path, pExitFifo->m_Path}
						, CFile::fs_GetCurrentDirectory()
						, nullptr
					)
				;
				LaunchParams.m_bThreaded = true;

				struct CState
				{
					NAtomic::TCAtomic<CProcessLaunch *> m_pLaunch = nullptr;
					NThread::CEvent m_LaunchedEvent;
					NThread::CEvent m_ExitedEvent;
				};

				NStorage::TCSharedPointer<CState> pState = fg_Construct();

				// Closing stdin takes the same lock as the blocked writer. The launch must cancel the write before calling either handler.
				LaunchParams.m_fOnStateChange = [pState](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
							pState->m_LaunchedEvent.f_SetSignaled();
						else if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						{
							pState->m_pLaunch.f_Load()->f_CloseStdIn();
							pState->m_ExitedEvent.f_SetSignaled();
						}
					}
				;
				LaunchParams.m_fOnOutput = [pState](EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
						if (_OutputType == EProcessLaunchOutputType_GeneralError && _Output.f_StartsWith("Process terminated due to signal"))
							pState->m_pLaunch.f_Load()->f_CloseStdIn();
					}
				;

				NStorage::TCUniquePointer<CProcessLaunch> pLaunch = fg_Construct(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree);
				pState->m_pLaunch.f_Store(pLaunch.f_Get());

				// Wait for the launch notification because the stdin pipe may be unavailable during startup.
				DMibAssertFalse(pState->m_LaunchedEvent.f_WaitTimeout(60.0));

				pid_t EscapeeID = 0;
				auto KillEscapee = g_OnScopeExit / [&]
					{
						if (EscapeeID > 0)
							kill(EscapeeID, SIGKILL);
					}
				;

				auto WriteCheckout = NConcurrency::fg_BlockingActor();
				NConcurrency::TCFuture<void> SendResult =
					(
						NConcurrency::g_Dispatch(WriteCheckout) / [pLaunch = pLaunch.f_Get()]
						{
							CIOByteVector Input;
							Input.f_SetLen(16 * 1024 * 1024);
							pLaunch->f_SendStdInBinary(Input);
						}
					)
				;

				auto BlockingCheckout = NConcurrency::fg_BlockingActor();
				auto IDLine = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pIDFifo]
						{
							return pIDFifo->f_ReadLine(30.0);
						}
					)
				;
				DMibAssertTrue(IDLine);
				EscapeeID = IDLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);

				bool bOrphaned = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pOrphanedFifo]
						{
							return !!pOrphanedFifo->f_ReadLine(30.0);
						}
					)
				;
				DMibAssertTrue(bOrphaned);

				DMibExpectTrue(pExitFifo->f_Signal());

				bool bTimedOut = co_await
					(
						NConcurrency::g_Dispatch(BlockingCheckout) / [pState]
						{
							return pState->m_ExitedEvent.f_WaitTimeout(60.0);
						}
					)
				;
				if (bTimedOut)
				{
					// If the callback is blocked closing stdin, joining the launch thread would prevent the test from reporting the timeout.
					pLaunch.f_Detach();
				}
				DMibAssertFalse(bTimedOut);

				co_await fg_Move(SendResult).f_Timeout(60.0, "Timed out waiting for the stdin write");

				pLaunch.f_Clear();
			}

			co_return {};
		};
	}
#endif

#ifndef DPlatformFamily_Windows
	void CProcessLaunchFeatures_Tests::f_TestMemoryStatistics()
	{
		DMibTestSuite("Memory Statistics")
		{
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sleep", {"120"}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;

			CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

#	ifdef DPlatformFamily_Linux
			bool bCanSample = access("/proc/self/smaps_rollup", R_OK) == 0; // Added in Linux 4.14
#	else
			bool bCanSample = true;
#	endif
			CProcessStatistics Running;
			CStopwatch Stopwatch(true);
			while (bCanSample && Running.m_Statistics.f_IsEmpty() && Stopwatch.f_GetTime() < 30.0 * NTest::gc_TimeoutMultiplier)
			{
				Running = Launch.f_GetMemoryStatistics();
				NSys::fg_Thread_Sleep(0.01f);
			}

			DMibExpect(Running.m_Statistics.f_IsEmpty(), ==, !bCanSample);
#	ifdef DPlatformFamily_Linux
			if (bCanSample)
			{
				auto *pResident = Running.m_Statistics.f_FindEqual("Resident size");
				DMibAssertTrue(pResident != nullptr);
				DMibExpect(pResident->m_Value, >, 0.0);
			}
#	endif

			Launch.f_Close(EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

			DMibExpectTrue(Launch.f_GetMemoryStatistics().m_Statistics.f_IsEmpty());
		};
	}
#endif

#ifdef DPlatformFamily_Linux
	void CProcessLaunchFeatures_Tests::f_TestForkedMemoryStatistics()
	{
		DMibTestSuite("Memory Statistics Before Execute")
		{
			if (access("/proc/self/smaps_rollup", R_OK) != 0)
				return; // Added in Linux 4.14

			// A forked child shares the memory of this process until it executes the target
			CByteVector Ballast;
			Ballast.f_SetLen(256 * 1024 * 1024);
			for (umint iByte = 0; iByte < Ballast.f_GetLen(); iByte += 4096)
				Ballast[iByte] = 1;

			// Sampling starts right after the fork, so without the check for the execute the first sample is of this process
			for (umint iLaunch = 0; iLaunch < 20; ++iLaunch)
			{
				CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sleep", {"120"}, CFile::fs_GetCurrentDirectory(), nullptr);
				LaunchParams.m_bThreaded = true;
				LaunchParams.m_bForceFork = true;

				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				fp64 ResidentSize = 0.0;
				CStopwatch Stopwatch(true);
				while (ResidentSize == 0.0 && Stopwatch.f_GetTime() < 30.0 * NTest::gc_TimeoutMultiplier)
				{
					auto Statistics = Launch.f_GetMemoryStatistics();
					if (auto *pResident = Statistics.m_Statistics.f_FindEqual("Resident size"))
						ResidentSize = pResident->m_Value;
					else if (Stopwatch.f_GetTime() > 0.1)
						NSys::fg_Thread_Sleep(0.01f); // The child has had time to execute the target
				}

				DMibTest(DMibExpr(ResidentSize) > DMibExpr(0.0))(ETestFlag_Aggregated);
				DMibTest(DMibExpr(ResidentSize) < DMibExpr(128.0 * 1024 * 1024))(ETestFlag_Aggregated);

				if (ResidentSize == 0.0)
					break; // Every other launch would wait for the timeout too
			}
		};
	}
#endif

#ifdef DPlatformFamily_Windows
	void CProcessLaunchFeatures_Tests::f_TestConsoleWithoutWindow()
	{
		DMibTestSuite("Console Without Window") -> NConcurrency::TCFuture<void>
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				CStr Role = fg_GetSys()->f_GetEnvironmentVariable("MibTestConsoleRole");
				static NThread::CEvent s_StopArrived;
				static NAtomic::TCAtomic<umint> s_nStopsArrived = 0;
				auto fWaitForStopToArrive = [](umint _nStops)
					{
						SetConsoleCtrlHandler
							(
								[](DWORD _ControlType) -> BOOL
								{
									++s_nStopsArrived;
									s_StopArrived.f_SetSignaled();
									return FALSE; // Windows calls the handler of Core next.
								}
								, true
							)
						;
						DMibConOut("Waiting\n");

						CStopwatch Stopwatch(true);
						while (Stopwatch.f_GetTime() < 60.0)
						{
							s_StopArrived.f_ResetSignaled();
							if (s_nStopsArrived.f_Load() >= _nStops)
								break;

							s_StopArrived.f_WaitTimeout(60.0);
						}
					}
				;

				if (Role == "Wait" || Role == "WaitWithLateHandler" || Role == "WaitWithKeptRequest")
				{
					if (Role == "WaitWithKeptRequest")
					{
						// If the request were not kept, it would end this process at once.
						NProcess::NPlatform::fg_Process_EndOnTerminationRequest();
						NProcess::NPlatform::fg_Process_KeepTerminationRequest();
					}

					if (Role == "WaitWithLateHandler")
						fWaitForStopToArrive(1);
					else if (Role == "WaitWithKeptRequest")
					{
						fWaitForStopToArrive(2); // A parent process can repeat its request.
						NSys::fg_Thread_Sleep(0.5f);
					}

					NThread::CEvent StopEvent;
					auto Handler = NProcess::NPlatform::fg_Process_WaitForTermination
						(
							[&]
							{
								StopEvent.f_SetSignaled();
							}
						)
					;
					if (Role == "Wait")
						DMibConOut("Waiting\n");

					if (StopEvent.f_WaitTimeout(60.0))
						fg_TestSetReturnValue(1);
				}
				else if (Role == "WaitWithoutHandler")
				{
					DMibConOut("Waiting\n");
					NSys::fg_Thread_Sleep(60.0f);
				}
				else if (Role == "EndAfterRemovedHandler")
				{
					NProcess::NPlatform::fg_Process_KeepTerminationRequest();
					NProcess::NPlatform::fg_Process_WaitForTermination
						(
							[]
							{
							}
						)
					;

					// The request does not wait for another handler.
					fWaitForStopToArrive(1);
					NSys::fg_Thread_Sleep(20.0f);
				}
				else if (Role == "EndOnRepeatedCtrlC")
				{
					NProcess::NPlatform::fg_Process_KeepTerminationRequest();
					fWaitForStopToArrive(1);

					// A new process group starts with Ctrl+C disabled.
					SetConsoleCtrlHandler(nullptr, false);
					DMibConOut("Repeating\n");
					if (GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0))
						NSys::fg_Thread_Sleep(20.0f);
				}
				else if (Role == "EndOnRequest")
				{
					// After a removed handler, a request otherwise waits five seconds for the next one, and this process would end by itself before that.
					NProcess::NPlatform::fg_Process_WaitForTermination
						(
							[]
							{
							}
						)
					;
					NProcess::NPlatform::fg_Process_EndOnTerminationRequest();

					fWaitForStopToArrive(1);
					NSys::fg_Thread_Sleep(4.0f);
				}
				else
					DMibConOut("{} {}\n", GetConsoleCP() != 0 ? "Console" : "NoConsole", GetConsoleWindow() ? "Window" : "NoWindow");

				co_return {};
			}

			TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
			RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

			{
				DMibTestPath("Console");
				CProcessLaunchParams LaunchParams;
				LaunchParams.m_bConsoleWithoutWindow = true;

				CStr Console = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim();
				DMibExpect(Console, ==, "Console NoWindow");
			}

			{
				// Stopping a launch with no process must avoid sending a console control event to process group 0, which reaches every process on the console, including this test.
				DMibTestPath("Stop Failed Launch");

				auto fCheckStop = [&](CStr const &_Case, bool _bConsoleWithoutWindow)
					{
						DMibTestPath(_Case);

						NThread::CEvent FailedEvent;
						CProcessLaunchParams LaunchParams;
						LaunchParams.m_Target = CFile::fs_GetProgramDirectory() / "DoesNotExist.exe";
						LaunchParams.m_bCreateNewProcessGroup = true;
						LaunchParams.m_bConsoleWithoutWindow = _bConsoleWithoutWindow;
						LaunchParams.m_fOnStateChange = [&](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
							{
								if (_State.f_GetTypeID() == EProcessLaunchState_LaunchFailed)
									FailedEvent.f_SetSignaled();
							}
						;

						CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);
						DMibAssertFalse(FailedEvent.f_WaitTimeout(30.0));
						DMibExpectExceptionType(Launch.f_StopProcessGroup(), NException::CException);
					}
				;

				fCheckStop("Shared Console", false);
				fCheckStop("Own Console", true);
			}

			// A child that sets its handler after the stop still gets it, and one that sets no handler ends as well.
			for (auto pRole : {"Wait", "WaitWithLateHandler", "WaitWithKeptRequest", "WaitWithoutHandler", "EndAfterRemovedHandler", "EndOnRepeatedCtrlC", "EndOnRequest"})
			{
				// Stopping a child with its own console requires sending the control event from that console.
				DMibTestPath("Stop {}"_f << pRole);

				NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
				auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

				CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
				Launch.m_Params.m_bCreateNewProcessGroup = true;
				Launch.m_Params.m_bConsoleWithoutWindow = true;
				Launch.m_Params.m_Environment["MibTestConsoleRole"] = pRole;
				Launch.m_DestructFlags |= EProcessLaunchCloseFlag_TerminateProcessTree;

				NStorage::TCSharedPointer<NAtomic::TCAtomic<bool>> pRepeating = fg_Construct(false);
				NConcurrency::TCPromiseFuturePair<void> WaitingPromise;
				Launch.m_Params.m_fOnOutput = [pRepeating, WaitingPromise = fg_Move(WaitingPromise.m_Promise)](EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
						if (_OutputType == EProcessLaunchOutputType_StdOut && _Output.f_Find("Repeating") >= 0)
							pRepeating->f_Store(true);
						if (_OutputType == EProcessLaunchOutputType_StdOut && _Output.f_Find("Waiting") >= 0 && !WaitingPromise.f_IsSet())
							WaitingPromise.f_SetResult();
					}
				;

				NConcurrency::TCPromiseFuturePair<uint32> ExitedPromise;
				Launch.m_Params.m_fOnStateChange = [ExitedPromise = fg_Move(ExitedPromise.m_Promise)](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
							ExitedPromise.f_SetResult(_State.f_Get<EProcessLaunchState_Exited>());
					}
				;

				CStopwatch LaunchStopwatch(true);
				auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

				co_await fg_Move(WaitingPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the child to start waiting");

				CStopwatch Stopwatch(true);

				// A stop returns once the child has exited. The launch sends the second one after the first has been delivered.
				NConcurrency::TCFutureVector<uint32> Stops;
				LaunchActor(&CProcessLaunchActor::f_StopProcessGroup) > Stops;
				if (CStr(pRole) == "WaitWithKeptRequest")
					LaunchActor(&CProcessLaunchActor::f_StopProcessGroup) > Stops;
				co_await NConcurrency::fg_AllDone(Stops).f_Timeout(30.0, "Timed out stopping the child");

				uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the child to exit");
				DMibExpect(Stopwatch.f_GetTime(), <, 30.0);

				constexpr uint32 c_StatusControlCExit = 0xC000013A;
				CStr Role = pRole;
				DMibExpect(pRepeating->f_Load(), ==, Role == "EndOnRepeatedCtrlC"); // The first stop must not end the child.
				bool bSetsHandler = Role == "Wait" || Role == "WaitWithLateHandler" || Role == "WaitWithKeptRequest";

				// A child that has run for five seconds without a handler ends at once, so on a slow machine the late handler can come too late.
				if (Role != "WaitWithLateHandler" || ExitCode != c_StatusControlCExit || LaunchStopwatch.f_GetTime() < 5.0)
					DMibExpect(ExitCode, ==, bSetsHandler ? 0u : c_StatusControlCExit);
			}

			co_return {};
		};
	}
#endif

	void CProcessLaunchFeatures_Tests::f_TestStreamVersions()
	{
		DMibTestSuite("Stream Versions")
		{
			// Encode the older peers' wire formats independently of the current writer.
			auto fFeedVersion = [](NStream::TCBinaryStreamMemory<> &_Stream, uint32 _Version, CProcessLaunchParams const &_Params)
				{
					_Stream << _Version;
					_Stream << _Params.m_Operation;
					_Stream << _Params.m_Target;
					_Stream << _Params.m_Parameters;
					_Stream << _Params.m_WorkingDirectory;
					_Stream << _Params.m_ProcessGroup;
					_Stream << _Params.m_IconPath;
					_Stream << _Params.m_Prompt;

					_Stream << _Params.m_SandboxRoots;
					_Stream << _Params.m_Environment;
					if (_Version >= 0x105)
						_Stream << _Params.m_Limits;

					_Stream << _Params.m_LaunchType;
					_Stream << _Params.m_LaunchPriority;

					TCVector<uint8> Flags =
						{
							uint8(_Params.m_bMergeEnvironment)
							, uint8(_Params.m_bEnableStdRedirection)
							, uint8(_Params.m_bThreaded)
							, uint8(_Params.m_bSeparateStdErr)
							, uint8(_Params.m_bSandboxed)
							, uint8(_Params.m_bCopyRootToSandbox)
							, uint8(_Params.m_bShowLaunched)
							, uint8(_Params.m_bAllowLaunchedInForeground)
							, uint8(_Params.m_bAllowExecutableLocate)
							, uint8(_Params.m_bDisplayBusyCursor)
							, uint8(_Params.m_bStdOutPID)
						}
					;

					if (_Version >= 0x102)
					{
						Flags.f_Insert(uint8(_Params.m_bMakeEffectiveUserReal));
						Flags.f_Insert(uint8(_Params.m_bMakeEffectiveGroupReal));
					}
					if (_Version >= 0x104)
						Flags.f_Insert(uint8(_Params.m_bCreateNewProcessGroup));
					if (_Version >= 0x107)
						Flags.f_Insert(uint8(_Params.m_bForceFork));
					if (_Version >= 0x108)
						Flags.f_Insert(uint8(_Params.m_bLaunchInUserSession));
					if (_Version >= 0x109)
						Flags.f_Insert(uint8(_Params.m_bConsoleWithoutWindow));
					if (_Version >= 0x10a)
						Flags.f_Insert(uint8(_Params.m_bIncludeUserGroups));

					for (uint8 Flag : Flags)
						_Stream << Flag;

					_Stream << _Params.m_CPUUsage;
					_Stream << _Params.m_Elevation;

					if (_Version >= 0x103)
					{
						_Stream << _Params.m_RunAsUser;
						if (_Version >= 0x106)
							_Stream << _Params.m_RunAsUserPassword;
						_Stream << _Params.m_RunAsGroup;
					}
				}
			;

			// Use non-default sent values for fields that older versions can omit, and seed the receiver so retained values fail the checks.
			CProcessLaunchParams Sent;
			Sent.m_Target = "Target";
			Sent.m_Limits[EProcessLimit_FileSize].m_Value = 1;
			Sent.m_bMakeEffectiveUserReal = true;
			Sent.m_bMakeEffectiveGroupReal = true;
			Sent.m_bCreateNewProcessGroup = true;
			Sent.m_bForceFork = true;
			Sent.m_bLaunchInUserSession = false;
			Sent.m_bConsoleWithoutWindow = true;
			Sent.m_bIncludeUserGroups = true;
			Sent.m_RunAsUser = "SentUser";
			Sent.m_RunAsUserPassword = "SentPassword";
			Sent.m_RunAsGroup = "SentGroup";

			CProcessLaunchParams const Defaults;

			for (uint32 Version = 0x101; Version <= CProcessLaunchParams::EProtocolVersion_Current; ++Version)
			{
				DMibTestPath("{nfh}"_f << Version);

				NStream::TCBinaryStreamMemory<> Stream;
				if (Version == CProcessLaunchParams::EProtocolVersion_Current)
					Sent.f_Feed(Stream);
				else
					fFeedVersion(Stream, Version, Sent);

				CByteVector Data = Stream.f_GetVector();
				NStream::TCBinaryStreamMemoryRef<> Input(Data);

				auto fExpected = [&](uint32 _Since, auto const &_SentValue, auto const &_DefaultValue)
					{
						return Version >= _Since ? _SentValue : _DefaultValue;
					}
				;

				CProcessLaunchParams Received;
				Received.m_Limits[EProcessLimit_CpuTime].m_Value = 2;
				Received.m_bMakeEffectiveUserReal = !fExpected(0x102, bool(Sent.m_bMakeEffectiveUserReal), bool(Defaults.m_bMakeEffectiveUserReal));
				Received.m_bMakeEffectiveGroupReal = !fExpected(0x102, bool(Sent.m_bMakeEffectiveGroupReal), bool(Defaults.m_bMakeEffectiveGroupReal));
				Received.m_bCreateNewProcessGroup = !fExpected(0x104, bool(Sent.m_bCreateNewProcessGroup), bool(Defaults.m_bCreateNewProcessGroup));
				Received.m_bForceFork = !fExpected(0x107, bool(Sent.m_bForceFork), bool(Defaults.m_bForceFork));
				Received.m_bLaunchInUserSession = !fExpected(0x108, bool(Sent.m_bLaunchInUserSession), bool(Defaults.m_bLaunchInUserSession));
				Received.m_bConsoleWithoutWindow = !fExpected(0x109, bool(Sent.m_bConsoleWithoutWindow), bool(Defaults.m_bConsoleWithoutWindow));
				Received.m_bIncludeUserGroups = !fExpected(0x10a, bool(Sent.m_bIncludeUserGroups), bool(Defaults.m_bIncludeUserGroups));
				Received.m_RunAsUser = "ReceivedUser";
				Received.m_RunAsUserPassword = "ReceivedPassword";
				Received.m_RunAsGroup = "ReceivedGroup";

				Received.f_Consume(Input);

				DMibExpect(Received.m_Target, ==, Sent.m_Target);
				DMibExpectTrue(Received.m_Limits.f_FindEqual(EProcessLimit_CpuTime) == nullptr);
				DMibExpect(Received.m_Limits.f_FindEqual(EProcessLimit_FileSize) != nullptr, ==, Version >= 0x105);
				DMibExpect(bool(Received.m_bMakeEffectiveUserReal), ==, fExpected(0x102, bool(Sent.m_bMakeEffectiveUserReal), bool(Defaults.m_bMakeEffectiveUserReal)));
				DMibExpect(bool(Received.m_bMakeEffectiveGroupReal), ==, fExpected(0x102, bool(Sent.m_bMakeEffectiveGroupReal), bool(Defaults.m_bMakeEffectiveGroupReal)));
				DMibExpect(bool(Received.m_bCreateNewProcessGroup), ==, fExpected(0x104, bool(Sent.m_bCreateNewProcessGroup), bool(Defaults.m_bCreateNewProcessGroup)));
				DMibExpect(bool(Received.m_bForceFork), ==, fExpected(0x107, bool(Sent.m_bForceFork), bool(Defaults.m_bForceFork)));
				DMibExpect(bool(Received.m_bLaunchInUserSession), ==, fExpected(0x108, bool(Sent.m_bLaunchInUserSession), bool(Defaults.m_bLaunchInUserSession)));
				DMibExpect(bool(Received.m_bConsoleWithoutWindow), ==, fExpected(0x109, bool(Sent.m_bConsoleWithoutWindow), bool(Defaults.m_bConsoleWithoutWindow)));
				DMibExpect(bool(Received.m_bIncludeUserGroups), ==, fExpected(0x10a, bool(Sent.m_bIncludeUserGroups), bool(Defaults.m_bIncludeUserGroups)));
				DMibExpect(Received.m_RunAsUser, ==, fExpected(0x103, Sent.m_RunAsUser, Defaults.m_RunAsUser));
				DMibExpectTrue(Received.m_RunAsUserPassword == fExpected(0x106, Sent.m_RunAsUserPassword, Defaults.m_RunAsUserPassword));
				DMibExpect(Received.m_RunAsGroup, ==, fExpected(0x103, Sent.m_RunAsGroup, Defaults.m_RunAsGroup));
			}
		};
	}

#ifdef DPlatformFamily_Linux
	TCSet<gid_t> fg_GetSupplementaryGroups()
	{
		TCVector<gid_t> Groups;
		Groups.f_SetLen(fg_Max(getgroups(0, nullptr), 0));
		Groups.f_SetLen(fg_Max(getgroups(Groups.f_GetLen(), Groups.f_GetArray()), 0));

		TCSet<gid_t> Return;
		for (auto &Group : Groups)
			Return[Group];

		return Return;
	}
#endif

	void CProcessLaunchFeatures_Tests::f_TestRunAs()
	{
		DMibTestSuite(CTestCategory("Run As") << CTestGroup("SuperUser"))
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				DMibConOut("User: {} Group: {}", NSys::fg_UserManagement_GetProcessRealUserName(), NSys::fg_UserManagement_GetProcessRealGroupName());
#ifdef DPlatformFamily_Linux
				DMibConOut(" Supplementary: {vs}", fg_GetSupplementaryGroups());
#endif
				DMibConOut("\n");
				return;
			}
			CStr RunAsPath = fg_TestGetCurrentPath();

#ifdef DPlatformFamily_Linux
			// The groups of a root shell that must not reach the launched process
			TCSet<gid_t> OldGroups = fg_GetSupplementaryGroups();
			gid_t InheritedGroup = 0;
			DMibAssert(setgroups(1, &InheritedGroup), ==, 0);
			auto RestoreGroups = g_OnScopeExit / [&]
				{
					TCVector<gid_t> Groups;
					for (auto &Group : OldGroups)
						Groups.f_Insert(Group);

					setgroups(Groups.f_GetLen(), Groups.f_GetArray());
				}
			;
#endif
			for (umint iVariant = 0; iVariant < 4; ++iVariant)
			{
				bool bForceFork = (iVariant & 1) != 0;
				bool bUserSession = (iVariant & 2) != 0;

				DMibTestPath(bForceFork ? "Fork" : "No Fork");
				{
					DMibTestPath(bUserSession ? "User Session" : "No User Session");

					CStr Tmp;

					CStr TestGroup = "_MibProcessTestGroup{}"_f << (bForceFork ? "F" : "N") << (bUserSession ? "S" : "");
					CStr TestUser = "_MibProcessTestUser{}"_f << (bForceFork ? "F" : "N") << (bUserSession ? "S" : "");

					CStrSecure TestPassword = fg_RandomID() + "1aA@";

					auto fDeleteUser = [&]
						{
							if (NMib::NSys::fg_UserManagement_UserExists(TestUser, Tmp))
								NMib::NSys::fg_UserManagement_DeleteUser(TestUser);
						}
					;
					auto fDeleteGroup = [&]
						{
							if (NMib::NSys::fg_UserManagement_GroupExists(TestGroup, Tmp))
								NMib::NSys::fg_UserManagement_DeleteGroup(TestGroup);
						}
					;
					fDeleteUser();
					fDeleteGroup();

					CStr ExecutableToLaunch = CFile::fs_GetProgramPath();

					auto Attributes = CFile::fs_GetAttributes(ExecutableToLaunch);
					auto NewAttributes = Attributes | EFileAttrib_EveryoneExecute;
					if (NewAttributes != Attributes)
						CFile::fs_SetAttributes(ExecutableToLaunch, NewAttributes | EFileAttrib_UnixAttributesValid);

					CStr CreatedGID;
					NMib::NSys::fg_UserManagement_CreateGroup(TestGroup, CreatedGID);

					CStr HomeDir = CFile::fs_GetProgramDirectory() / "homes" / TestUser;

					CFile::fs_CreateDirectory(HomeDir);
#ifdef DPlatformFamily_macOS
					// Workaround flaky API
					for (umint iRetry = 0;; ++iRetry)
					{
						if (iRetry == 10)
						{
							CFile::fs_SetGroup(HomeDir, TestGroup);
							break;
						}
						else
						{
							try
							{
								CFile::fs_SetGroup(HomeDir, TestGroup);
								break;
							}
							catch (NException::CException const &)
							{
							}
						}

						NSys::fg_Thread_Sleep(10_ms);
					}
#else
					CFile::fs_SetGroup(HomeDir, TestGroup);
#endif

					CStr CreatedUID;
					fg_UserManagement_CreateUser(TestGroup, TestUser, TestPassword, "Test FullName", HomeDir, CreatedUID, NMib::NSys::EUserManagementCreateUserFlag_None);

					CFile::fs_SetOwner(HomeDir, TestUser);

					TCVector<CStr> RecursiveLaunchParams = {"--test", RunAsPath, "--process-recursive", "--logger", "Null"};
					RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

					CStr ExpectedOutput = "User: {} Group: {}"_f << TestUser << TestGroup;

#ifdef DPlatformFamily_Linux
					CStr TestExtraGroup = TestGroup + "E";
					auto fDeleteExtraGroup = [&]
						{
							if (NMib::NSys::fg_UserManagement_GroupExists(TestExtraGroup, Tmp))
								NMib::NSys::fg_UserManagement_DeleteGroup(TestExtraGroup);
						}
					;
					fDeleteExtraGroup();
					auto DeleteExtraGroup = g_OnScopeExitCatch / fDeleteExtraGroup;

					CStr CreatedExtraGID;
					NMib::NSys::fg_UserManagement_CreateGroup(TestExtraGroup, CreatedExtraGID);
					NMib::NSys::fg_UserManagement_AddUserToGroup(TestExtraGroup, TestUser);
					// Adding the user to a group also lists it as a member of its primary group
					NMib::NSys::fg_UserManagement_RemoveUserFromGroup(TestGroup, TestUser);

					gid_t GID = CreatedGID.f_ToInt(gid_t(0));
					gid_t ExtraGID = CreatedExtraGID.f_ToInt(gid_t(0));

					CStr ExpectedOutputWithGroups = "{} Supplementary: {vs}"_f << ExpectedOutput << TCSet<gid_t>{GID, ExtraGID};
					// The primary group of the user is not granted when another group was asked for
					CStr ExpectedOutputWithOtherGroup = "User: {} Group: {} Supplementary: {vs}"_f << TestUser << TestExtraGroup << TCSet<gid_t>{ExtraGID};
					ExpectedOutput += " Supplementary: {vs}"_f << TCSet<gid_t>{};

					for (CStr const &LaunchGroup : {TestGroup, TestExtraGroup, CStr()})
					{
						DMibTestPath("With User Groups And {}"_f << (LaunchGroup ? LaunchGroup : CStr("No Launch Group")));
						CProcessLaunchParams LaunchParams;
						LaunchParams.m_bForceFork = bForceFork;
						LaunchParams.m_bLaunchInUserSession = bUserSession;
						LaunchParams.m_RunAsUser = TestUser;
						LaunchParams.m_bIncludeUserGroups = true;
						LaunchParams.m_RunAsGroup = LaunchGroup;

						CStr Output = CProcessLaunch::fs_LaunchTool(ExecutableToLaunch, RecursiveLaunchParams, LaunchParams).f_Trim();
						DMibExpect(Output, ==, LaunchGroup == TestExtraGroup ? ExpectedOutputWithOtherGroup : ExpectedOutputWithGroups);
					}
#endif

					{
						DMibTestPath("Without Launch As");
						CProcessLaunchParams LaunchParams;
						LaunchParams.m_bForceFork = bForceFork;
						LaunchParams.m_bLaunchInUserSession = bUserSession;

						CStr Output = CProcessLaunch::fs_LaunchTool(ExecutableToLaunch, RecursiveLaunchParams, LaunchParams).f_Trim();
						DMibExpect(Output, !=, ExpectedOutput);
					}
					{
						DMibTestPath("With Launch As");
						CProcessLaunchParams LaunchParams;
						LaunchParams.m_bForceFork = bForceFork;
						LaunchParams.m_bLaunchInUserSession = bUserSession;
						LaunchParams.m_RunAsUser = TestUser;
						LaunchParams.m_RunAsGroup = TestGroup;

						CStr Output = CProcessLaunch::fs_LaunchTool(ExecutableToLaunch, RecursiveLaunchParams, LaunchParams).f_Trim();
						DMibExpect(Output, ==, ExpectedOutput);
					}

					fDeleteUser();
					fDeleteGroup();
				}
			}
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestPriority(bool _bForceFork)
	{
		DMibTestSuite("Priority")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
				DMibConOut("{}\n", int32(NProcess::NPlatform::fg_Process_GetPriority()));
			else
			{
				TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
				RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

				{
					DMibTestPath("Without Priority");
					CProcessLaunchParams LaunchParams;
					LaunchParams.m_bForceFork = _bForceFork;

					int32 ThisPriority = NProcess::NPlatform::fg_Process_GetPriority();

					int32 Priority = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim().f_ToInt(int32(EExecutionPriority_Normal));
					DMibExpect(Priority, ==, ThisPriority);
				}
				{
					DMibTestPath("With Priority");
					CProcessLaunchParams LaunchParams;
					LaunchParams.m_bForceFork = _bForceFork;
					LaunchParams.m_LaunchPriority = EExecutionPriority_Lowest;

					int32 Priority = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim().f_ToInt(int32(EExecutionPriority_Normal));
					DMibExpect(Priority, ==, EExecutionPriority_Lowest);
				}
			}
		};
	}

#ifndef DPlatformFamily_Windows
	void CProcessLaunchFeatures_Tests::f_TestLimits(bool _bForceFork)
	{
		DMibTestSuite("Limits")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				rlimit Limits;
				if (!getrlimit(RLIMIT_FSIZE, &Limits))
				{
					DMibConOut("Current: {} Max: {}\n", Limits.rlim_cur, Limits.rlim_max);
					return;
				}

				DMibConOut("Error getting rlimit\n");
			}
			else
			{
				TCVector<CStr> RecursiveLaunchParams = {"--test", fg_TestGetCurrentPath(), "--process-recursive", "--logger", "Null"};
				RecursiveLaunchParams.f_Insert(fs_GetTestGroups());

				umint TryLimitCur = 4 * 1024 * 1024;
				umint TryLimitMax = 8 * 1024 * 1024;

				CStr ExpectedOutput = "Current: {} Max: {}"_f << TryLimitCur << TryLimitMax;
				{
					DMibTestPath("Without Limits");
					CProcessLaunchParams LaunchParams;
					LaunchParams.m_bForceFork = _bForceFork;

					CStr Output = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim();
					DMibExpect(Output, !=, ExpectedOutput);
				}
				{
					DMibTestPath("With Limits");
					CProcessLaunchParams LaunchParams;

					LaunchParams.m_bForceFork = _bForceFork;

					auto &Limit = LaunchParams.m_Limits[EProcessLimit_FileSize];
					Limit.m_Value = TryLimitCur;
					Limit.m_MaxValue = TryLimitMax;

					CStr Output = CProcessLaunch::fs_LaunchTool(CFile::fs_GetProgramPath(), RecursiveLaunchParams, LaunchParams).f_Trim();
					DMibExpect(Output, ==, ExpectedOutput);
				}
			}
		};
	}
#endif

#ifdef DPlatformFamily_macOS
	// The test inherits the helper's EXC_BAD_ACCESS port. The malloc override replaces it with the memory manager's
	// handler, so the report from the child shows which port survives launch.
	void CProcessLaunchFeatures_Tests::f_TestInheritedExceptionPorts()
	{
		DMibTestSuite("Inherited Exception Ports")
		{
			CStr HelperPath = CFile::fs_GetProgramDirectory() / "Test_Malterlib_Helper_Process_ExceptionPorts";

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				DMibConOut("{}\n", CProcessLaunch::fs_LaunchTool(HelperPath, {"--report"}).f_Trim());
				return;
			}

			CStr TestPath = fg_TestGetCurrentPath();
			auto fReportedPort = [&](exception_behavior_t _Behavior) -> CStr
				{
					TCVector<CStr> Params =
						{
							"--spawn"
							, "{}"_f << uint32(_Behavior)
							, CFile::fs_GetProgramPath()
							, "--test"
							, TestPath
							, "--process-recursive"
							, "--logger"
							, "Null"
						}
					;
					Params.f_Insert(fs_GetTestGroups());

					return CProcessLaunch::fs_LaunchTool(HelperPath, Params).f_Trim();
				}
			;

			auto fInheritedPort = [](exception_behavior_t _Behavior) -> CStr
				{
					return "Port {} {}"_f << uint32(_Behavior) << MACHINE_THREAD_STATE;
				}
			;

#	ifdef DTestBreakpadActive
			// Breakpad replaces the helper's port with an EXCEPTION_DEFAULT port. The malloc override clears that port
			// for the child.
			CStr BreakpadPort = fg_MalterlibMallocOverride_Enabled() ? CStr("Null") : CStr("Port {} {}"_f << uint32(EXCEPTION_DEFAULT) << THREAD_STATE_NONE);
#	endif

			{
				DMibTestPath("Identity Behavior");
				exception_behavior_t Behavior = EXCEPTION_STATE_IDENTITY | MACH_EXCEPTION_CODES;
#	ifdef DTestBreakpadActive
				DMibExpect(fReportedPort(Behavior), ==, BreakpadPort);
#	else
				DMibExpect(fReportedPort(Behavior), ==, fg_MalterlibMallocOverride_Enabled() ? CStr("Null") : fInheritedPort(Behavior));
#	endif
			}
			{
				DMibTestPath("State Behavior");
				exception_behavior_t Behavior = EXCEPTION_STATE | MACH_EXCEPTION_CODES;
#	ifdef DTestBreakpadActive
				DMibExpect(fReportedPort(Behavior), ==, BreakpadPort);
#	else
				DMibExpect(fReportedPort(Behavior), ==, fInheritedPort(Behavior));
#	endif
			}
		};
	}
#endif

	void CProcessLaunchFeatures_Tests::f_DoTests()
	{
		DMibTestCategory("No Fork")
		{
			f_TestProcessGroup(false);
			f_TestTerminateOrphanedTree(false);
			f_TestActorStopAfterExit();
			f_TestActorDestroyAfterExit();
			f_TestActorOutputFlowControl();
			f_TestActorStdInWriteOutputBound();
			f_TestActorTerminatePausedOutput();
			f_TestDispatchedOutputFlowControl();
			f_TestOutputHandledWhenDispatchReturns();
			f_TestDispatchedStdInBeforeOutput();
			f_TestActorUnfinishedLineBound();
			f_TestPriority(false);
#ifdef DPlatformFamily_Windows
			f_TestConsoleWithoutWindow();
#else
			f_TestLimits(false);
			f_TestCloseTreeHoldingOutput(false);
			f_TestMemoryStatistics();
			f_TestOutputResumeWakeups();
			f_TestPausedOutputAtExit();
			f_TestReapWhileOutputPaused();
			f_TestPipeThatPausedOutputReadsLast();
			f_TestStopOncePerClose();
			f_TestActorStopAfterReapWhileOutputPaused();
			f_TestActorTerminateTreeAtReapWhileOutputPaused();
			f_TestStopDuringStartup(false);
			f_TestSynchronousLaunchRunsBeforeClose(false);
			f_TestStopFromLaunchedCallback();
			f_TestTerminatedTreeSurvivorOutput();
			f_TestSignalClosedLaunch();
			f_TestActorDestroyWithStdInHeldByEscapee();
			f_TestExitCallbackClosesStdInHeldByEscapee();
#endif
#ifdef DPlatformFamily_macOS
			f_TestInheritedExceptionPorts();
#endif
		};

#ifndef DPlatformFamily_Windows
		DMibTestCategory("Fork")
		{
			f_TestProcessGroup(false);
			f_TestTerminateOrphanedTree(true);
			f_TestPriority(false);
			f_TestLimits(false);
			f_TestCloseTreeHoldingOutput(true);
#	ifdef DPlatformFamily_Linux
			f_TestForkedMemoryStatistics();
#	endif
			f_TestStopDuringStartup(true);
			f_TestSynchronousLaunchRunsBeforeClose(true);
		};
#endif
#ifndef DPlatformFamily_Windows
		f_TestRunAs();
#endif
		f_TestStreamVersions();
	}

	DMibTestRegister(CProcessLaunchFeatures_Tests, Malterlib::Process);
}
