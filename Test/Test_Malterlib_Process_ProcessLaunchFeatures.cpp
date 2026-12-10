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
#include <Mib/Stream/Streams/Vector>

#ifdef DPlatformFamily_Windows
#	include <Windows.h>
#else
#	include <sys/resource.h>
#	include <sys/stat.h>
#	include <sys/wait.h>
#	include <errno.h>
#	include <fcntl.h>
#	include <poll.h>
#	include <signal.h>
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

	// The calls that a launch dispatches, which the test runs when it chooses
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

	// The times a launch has stopped reading because of the paused output
	struct COutputPauses
	{
		bool f_WaitFor(umint _nPauses, fp64 _Timeout);

		NAtomic::TCAtomic<umint> m_nPauses = 0;
		NThread::CEvent m_PausedEvent;
	};

#ifndef DPlatformFamily_Windows
	// A named pipe that the test and the processes it launches signal each other through, a line for each signal. The test keeps it open for
	// reading and writing, so a process opens it either way without waiting, and a line stays until it is read.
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

	// Tells when a process is reaped, by its launch or, for an orphan, by the process that adopted it. A zombie can still be signaled, so whether a
	// process can be signaled doesn't tell whether it has been reaped. macOS can't watch a process that has exited, so the watch has to be made
	// before the process exits.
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

	// Returns false when fewer than _nDispatched calls have been dispatched in all by the timeout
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

	// Runs the calls as they are dispatched until _fDone, which a call makes true. Returns false when that hasn't happened by the timeout.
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

	// Returns false when the launch hasn't stopped reading _nPauses times in all by the timeout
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

	// The future is resolved the first time that the launch stops reading because of the paused output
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
	// The suite lock keeps concurrent runs of a suite in one deployment apart, and the path of the test tells the categories that run concurrently
	// apart, so the named pipe belongs to this run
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

	// Returns the line without its line break, or nothing when no whole line has been written by the timeout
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

	// Waits for a child of this process to exit and leaves it to its launch to reap. A child that its launch has reaped has exited.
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

		// NOTE_REAP is deprecated, but it is the only notification of a reap
		struct kevent Event;
		DMibDeprecatedSuppressStart
		EV_SET(&Event, uintptr_t(mp_ProcessID), EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_REAP, 0, nullptr);
		DMibDeprecatedSuppressStop

		if (kevent(mp_KQueue, &Event, 1, nullptr, 0, nullptr) == -1)
		{
			int ErrNo = errno;
			close(mp_KQueue);
			DMibError("Failed to watch process {} for its reap: errno {}"_f << mp_ProcessID << ErrNo);
		}
#	endif
	}

	CReapWatch::~CReapWatch()
	{
#	ifdef DPlatformFamily_macOS
		close(mp_KQueue);
#	endif
	}

	// Returns false when the process hasn't been reaped by the timeout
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
				return true;

			if (nEvents == -1 && errno != EINTR)
				return false;
		}
#	else
		// Linux has no notification of a reap, so this polls
		while (!(kill(pid_t(mp_ProcessID), 0) == -1 && errno == ESRCH))
		{
			if (Stopwatch.f_GetTime() >= _Timeout)
				return false;

			NSys::fg_Thread_Sleep(0.001f);
		}

		return true;
#	endif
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

	// Writes _Output to stdout, and creates _PassedFile once more than _nPassedBytes of it have been written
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
			// More than the limit, the reads that pass it, the unfinished line and the pipe hold, so the process passes it only when the launch reads
			// output whose callbacks haven't completed
			constexpr umint c_nPassedBytes = 4 * 1024 * 1024;

			// The suite lock keeps concurrent runs of this suite in one deployment apart, so the file belongs to this run.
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

			// The callbacks run on a blocking actor that the test holds, so their futures complete only once the test releases it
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

			// The launch reads nothing more once it has stopped reading, so the process can't get past the marker before the test releases the consumer
			co_await fg_Move(OutputPaused).f_Timeout(60.0, "Timed out waiting for the launch to stop reading");
			DMibExpectFalse(CFile::fs_FileExists(PassedFile));

			// The reading resumes as the futures of the callbacks complete
			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out releasing the consumer");

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the exit");
			DMibExpect(ExitCode, ==, 0);
			DMibExpectTrue(CFile::fs_FileExists(PassedFile));

			// The callbacks run in order on the consumer, which handles the output before the exit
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
			// More than the limit, the reads that pass it, the unfinished line and the pipe hold, so the process passes it only when the launch reads
			// output whose callbacks haven't completed
			constexpr umint c_nPassedBytes = 4 * 1024 * 1024;
			// More than the stdin pipe holds, so the write waits for the process, which reads its stdin only after it has written all its output
			constexpr umint c_nInputBytes = 1024 * 1024;

			// The suite lock keeps concurrent runs of this suite in one deployment apart, so the file belongs to this run.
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
				// The output waits for the stdin write to start, so the write is in progress when the launch stops reading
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

				// The test waits in the stdin write until this process has read all of it, so a process that can't get to it ends itself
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

			// The callbacks run on a blocking actor that the test holds once it has seen the launch, so their futures complete only once the test
			// releases it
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

			// A threaded launch takes stdin only once it has its process, which it reports as launched before any output
			co_await fg_Move(LaunchedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the launch");
			NConcurrency::TCFuture<void> HoldConsumer = NConcurrency::g_Dispatch(Consumer) / [pReleaseConsumer]
				{
					pReleaseConsumer->f_Wait();
				}
			;

			// The write waits until the process reads its stdin, as a ticket reply to a process that doesn't read its stdin does. The process writes
			// its output only once the write has started.
			NConcurrency::TCFuture<void> SendStdIn = LaunchActor(&CProcessLaunchActor::f_SendStdIn, Input);

			// Without the pause while the write waits the launch never stops reading, and reads what the process writes past the marker
			co_await fg_Move(OutputPaused).f_Timeout(60.0, "Timed out waiting for the launch to stop reading");
			DMibExpectFalse(CFile::fs_FileExists(PassedFile));

			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out releasing the consumer");

			co_await fg_Move(SendStdIn).f_Timeout(60.0, "Timed out sending stdin");

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the exit");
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
			// More than the limit, so the output of the first callback pauses the reading while the callback runs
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

			// The first output callback holds the blocking actor that it runs on until the test releases it, so the output waits to be handled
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

			// The output of a callback counts until the callback returns, so once the first callback runs the reading is paused
			co_await fg_Move(CallbackStarted.m_Future).f_Timeout(60.0, "Timed out waiting for the output callback");

			// The termination is resolved by the exit, which the launch reports once it has read the output that the terminated tree left
			auto TerminateResult = co_await LaunchActor(&CProcessLaunchActor::f_TerminateProcessTree)
				.f_Timeout(30.0, "Timed out terminating a process whose output waits to be handled")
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
			// More than the limit, the reads that pass it and the pipe hold, so the process passes it only when the launch reads output whose calls
			// haven't run
			constexpr umint c_nPassedBytes = 1024 * 1024;

			// The suite lock keeps concurrent runs of this suite in one deployment apart, so the file belongs to this run.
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

			// The test runs the dispatched calls only once it has checked that the process waits in its writes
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

			// A closed launch reads its output without pausing, so the close ends also when the exit isn't reported, and it blocks until the launch
			// thread is done with the callbacks
			{
				CProcessLaunch Launch(Params, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				// The launch reads nothing more once it has stopped reading, so the process can't get past the marker before the calls run
				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 60.0));
				DMibExpectFalse(CFile::fs_FileExists(PassedFile));

				// The reading resumes as the dispatched calls return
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

			// The consumer keeps the last call it ran until it gets the next one, and a read can pass the limit alone, so the reading resumes only when
			// the output counts as handled once its call returns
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

					// A closed launch reads its output without pausing, so the close ends also when the exit isn't reported, and it blocks until the launch
					// thread is done with the callbacks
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
			// The process writes more than the limit and its pipe hold before it reads its stdin, and the dispatched launched callback sends more
			// stdin than the stdin pipe holds, so the process reads the stdin only when the launch reads output while the dispatcher waits in the write
			constexpr umint c_nChunkBytes = 64 * 1024;
			constexpr umint c_nOutputBytes = 16 * c_nChunkBytes;
			constexpr umint c_nInputBytes = 16 * c_nChunkBytes;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				// The test waits in the stdin write until this process reads its stdin, so a process that can't get to it ends itself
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
					// The callbacks that are dispatched after the launch is gone don't send to it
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
			// The limit is a whole number of these characters. The launched process fills the unfinished line to the limit, then writes the first one,
			// two or three bytes of a character alone and writes the rest only after the test has received the output that passes the limit, so the
			// read that passes the limit ends in the middle of that character whatever the pipe reads are.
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

					// The test sends a line on stdin for each output with line characters that it receives
					co_await StdInActor(&CStdInActor::f_ReadLine).f_Timeout(50.0, "Timed out waiting for the test to receive the output");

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

					// The line character is the only output that isn't ASCII
					umint nLineBytes = 0;
					for (ch8 const *pChar = _Output.f_GetStr(); *pChar; ++pChar)
					{
						if (uch8(*pChar) > 0x7F)
							++nLineBytes;
					}

					if (!nLineBytes)
						return;

					// Until the exit, the launch passes on line characters only when it has read past the limit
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

			uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the exit");
			DMibExpect(ExitCode, ==, 0);
			co_await NConcurrency::fg_AllDone(pReceived->m_Acknowledgements);

			// The launch actor passes on the output it flushes at the exit before it passes on the exit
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

			// The shell exits once the test watches it, and the background process that ignores SIGTERM writes once the test has seen the shell
			// exit, which wakes the launch to reap the shell, and then keeps the output open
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

				// The shell ignores SIGTERM, so the close waits for it to exit
				auto ReleaseShell = g_OnScopeExit / [&]
					{
						if (!ExitFifo.f_Signal() || !WriteFifo.f_Signal())
							DMibConErrOut("Failed to signal the shell\n");
					}
				;

				DMibAssertFalse(LaunchedEvent.f_WaitTimeout(30.0));
				CReapWatch ReapWatch(ProcessID.f_Load());
				DMibExpectTrue(ExitFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID.f_Load()));
				DMibExpectTrue(WriteFifo.f_Signal());

				// Once the launch has reaped the shell it waits for the end of the output, which is where the close has to reach it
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
			// Each read passes the limit and is handled by the time its dispatch returns, so each read resumes the output and wakes the launch.
			// The background process writes once the test has seen the shell exit, where the launch reads to the end of the output.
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

			// A launch that times out is left running, so its callbacks keep their state alive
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
				// The launch thread waits in its own wakeup, which closing the launch would wait for too. The detached launch keeps the test process
				// from shutting down, so the runner's timeout ends and reports the run.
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

			// The background process writes the output that pauses the reading once the test has seen the shell exit, and then keeps stdout and
			// stderr open without output until the test lets it exit, so the launch waits for the end of the output with its wakeup pipe and both
			// output pipes polled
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

			// The launch is paused once output follows the launched call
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

			// The close blocks until the launch thread is done with the callbacks
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				// The tree termination misses the background process, whose parent has exited, so the close waits for it to exit
				auto ReleaseBackground = g_OnScopeExit / [&]
					{
						if (!WriteFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to signal the background process\n");
					}
				;

				DMibAssertTrue(Dispatched.f_WaitForDispatched(1, 30.0));
				pid_t ProcessID = pid_t(Launch.f_GetProcessID());
				DMibAssert(ProcessID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID));
				DMibExpectTrue(WriteFifo.f_Signal());

				// The launch reads the output, which pauses the reading, and reaps the shell, which has exited, before it waits for the end of the output
				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));

				// The exit follows the output that the launch has read, also when the output waits to be handled, so the launch has found the end of
				// the output while the output is paused once the exit is dispatched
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

			// The first output pauses the reading, and the shell writes the rest once the test has seen the launch read the first, so the shell
			// leaves output in both stdout and stderr when it exits, and no end of a pipe that the launch polls tells it that the shell has exited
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
			LaunchParams.m_PausedOutputExitCheckInterval = 0.01;

			// The launch is paused once output follows the launched call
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

			// The close blocks until the launch thread is done with the callbacks
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));

				pid_t ProcessID = pid_t(Launch.f_GetProcessID());
				DMibAssert(ProcessID, >, 0);
				CReapWatch ReapWatch((umint)ProcessID);
				DMibExpectTrue(ContinueFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(ProcessID));

				// The launch reaps the shell while its output waits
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

			// Every read pauses the output. The read of the first stdout output empties its pipe. The shell then writes to stderr and to stdout
			// before the test resumes the reading, so stdout would pause the output again before stderr is read unless stderr goes first.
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

			// The close blocks until the launch thread is done with the callbacks
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				// The shell waits for the test, which lets it go on also when a check fails
				auto ReleaseShell = g_OnScopeExit / [&]
					{
						if (!ContinueFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to signal the shell\n");
					}
				;

				// The launched call and the first output. The shell writes the rest once the launch has stopped reading, so the reading pauses
				// after the first output and not after what the shell writes next.
				DMibAssertTrue(Dispatched.f_WaitForDispatched(2, 30.0));
				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 30.0));
				DMibExpectTrue(ContinueFifo.f_Signal());
				DMibAssertTrue(WrittenFifo.f_ReadLine(30.0));

				// Handling the first output resumes the reading, which pauses again after one read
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

			// The shell exits with the number of SIGTERMs it got. After the first it writes output, and each read of that output resumes the reading
			// and wakes the launch. The shell exits once the test has received all the output, so it gets the SIGTERMs of all the wakeups. The trap
			// also ends a read that it interrupts. The shell opens the named pipes read-write once, before the trap, as an open of a named pipe that
			// has no other end blocks, and a SIGTERM that interrupts it runs a trap that would block in an open of its own.
			CStr Script
				= "exec 3<>\"$1\" 4<>\"$2\"; n=0; trap 'n=$((n + 1)); echo >&3' TERM; echo ready; read Line <&3; /usr/bin/head -c {} /dev/zero; read Line <&4; exit $n"_f << c_nOutputBytes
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

			// The close blocks until the launch thread is done with the callbacks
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
			// The first output pauses the reading, and the shell writes the rest only after the test has seen the launch stop reading, so the rest
			// stays in the stdout pipe when the shell exits. A background process that holds only stderr ends it once the test has seen the shell exit,
			// which wakes the launch to reap the shell. The launch reports the exit only once the rest of the output has been read.
			CStr Script = "echo $$ > \"$1\"; printf xxxx; read Line < \"$2\"; printf yyyy; (exec 1>&-; read Line < \"$3\") & echo $! > \"$1\"; exit 3";

			for (bool bGroup : {false, true})
			{
				DMibTestPath(bGroup ? "Group" : "Process");

				NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
				CTestFifo ContinueFifo("Continue");
				CTestFifo ExitFifo("Exit");

				NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
				auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

				// The output is handled on a blocking actor that the test holds, so the output waits to be handled until the test releases it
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

				// The shell and the background process wait for the test, which lets them go on also when a check fails
				auto ReleaseProcesses = g_OnScopeExit / [&]
					{
						if (!ContinueFifo.f_Signal() || !ExitFifo.f_Signal())
							DMibConErrOut("Failed to signal the shell\n");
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

				co_await fg_Move(OutputPaused).f_Timeout(30.0, "Timed out waiting for the launch to stop reading");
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

				// The shell writes the ID of the background process before it exits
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
					// The background process leaves the group once the process that adopted it has reaped it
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

				// The stop waits for the exit, and the signal after it, which the actor handles after the stop, goes nowhere
				NConcurrency::TCFuture<uint32> StopFuture = LaunchActor(bGroup ? &CProcessLaunchActor::f_StopProcessGroup : &CProcessLaunchActor::f_StopProcess);
				auto SignalResult = co_await LaunchActor(&CProcessLaunchActor::f_Signal, int32(SIGTERM)).f_Timeout(30.0, "Timed out signaling").f_Wrap();
				DMibExpectTrue(SignalResult);

				pReleaseConsumer->f_SetSignaled();
				co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out releasing the consumer");

				auto StopResult = co_await fg_Move(StopFuture).f_Timeout(30.0, "Timed out stopping").f_Wrap();
				DMibAssertTrue(StopResult);
				DMibExpect(*StopResult, ==, 3);

				uint32 ExitCode = co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the exit");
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

			// The first output pauses the reading, and the shell writes the rest only after the test has seen the launch stop reading, so the shell
			// leaves output in both stdout and stderr when it exits. No end of a pipe that the launch polls tells it that the shell has exited, so the
			// launch reaps the shell at the timeout of its poll, which the tree termination right after the exit can overlap.
			CStr Script = "echo $$ > \"$1\"; printf xxxx; read Line < \"$2\"; printf yyyy; printf zzzz >&2; exit 3";

			NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
			auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

			// The output is handled on a blocking actor that the test holds, so the output waits to be handled until the test releases it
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

			// The shell waits for the test, which lets it go on also when a check fails
			auto ReleaseShell = g_OnScopeExit / [&]
				{
					if (!ContinueFifo.f_Signal())
						DMibConErrOut("Failed to signal the shell\n");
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

			co_await fg_Move(OutputPaused).f_Timeout(30.0, "Timed out waiting for the launch to stop reading");
			DMibExpectTrue(ContinueFifo.f_Signal());

			// A terminated shell would exit with SIGKILL instead of its exit code, so the termination comes once the shell has exited, which leaves it
			// to the launch to reap
			bool bExited = co_await
				(
					NConcurrency::g_Dispatch(BlockingCheckout) / [ProcessID]
					{
						return fg_WaitForExitWithoutReaping(ProcessID);
					}
				)
			;
			DMibAssertTrue(bExited);

			// The termination of a tree whose process the launch reaps meanwhile terminates nothing and is resolved by the exit
			auto TerminateResult = co_await LaunchActor(&CProcessLaunchActor::f_TerminateProcessTree).f_Timeout(30.0, "Timed out terminating the tree").f_Wrap();
			DMibAssertTrue(TerminateResult);
			DMibExpect(*TerminateResult, ==, 3);

			pReleaseConsumer->f_SetSignaled();
			co_await fg_Move(HoldConsumer).f_Timeout(30.0, "Timed out releasing the consumer");

			// The output callbacks have run once the consumer handles a call after them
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
			// A threaded launch gets its process after the launch has been constructed, which is where the stop has to reach it. A forked child
			// creates its process group itself, which the stop can come before, so the launch is repeated to give the stop that chance. A
			// forked child runs with the SIGTERM handler of this process until it has called execve, so a stop that reaches it before that
			// would be caught there and the child would go on to run /bin/sleep.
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

			// The close flags of a launch that isn't threaded apply after the launched callback, which can wait for the process to get going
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

			// The process signals ready once it handles SIGTERM, and stopped when it gets it. A trapped signal ends the wait at once.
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

			// The callback waits for the process to handle the stop, as a callback that coordinates with the process over another channel does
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

			// The shell exits at once and leaves a writer, which a tree termination of a launch without its own process group doesn't find
			constexpr umint c_nWriterBytes = 256 * 1024 * 1024;
			CStr Script = "/bin/sh -c 'echo $$ > \"$1\"; exec /usr/bin/head -c {} /dev/zero' sh \"$1\" & exit 0"_f << c_nWriterBytes;

			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable("/bin/sh", {"-c", Script, "sh", IDFifo.m_Path}, CFile::fs_GetCurrentDirectory(), nullptr);
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_MaxUnhandledOutputBytes = 1;

			// The launch is paused once it has dispatched output. The test runs the calls only to measure the output that the launch has read.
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

			// The close reads the rest of the output without pausing once the writer is gone, and blocks until the launch thread is done with the
			// callbacks
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);

				auto WriterLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(WriterLine);
				WriterID = WriterLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(WriterID, >, 0);
				CReapWatch WriterReapWatch(WriterID);
				DMibAssertTrue(pOutputPauses->f_WaitFor(1, 30.0));
				DMibAssertTrue(fg_WaitForExitWithoutReaping(Launch.f_GetProcessID()));

				// The writer can end at once, as the launch closes the pipes after its bounded read, so whether it survived the termination is
				// checked only by the escapee tests.
				Launch.f_TerminateProcessTree();

				// The launch reads what the terminated tree left without pausing, and then ends the output and closes the pipes, which ends the
				// writer as it writes. Without the bound it reads what the writer goes on to write and never stops.
				DMibAssertTrue(WriterReapWatch.f_Wait(30.0));
				WriterID = 0;
				Dispatched.f_RunDispatched();
				DMibExpect(nReceivedBytes, <=, 1024 * 1024);
			}

			Dispatched.f_Clear();
		};

		DMibTestSuite("Terminated Tree Escapee Holding Output")
		{
			CTestFifo IDFifo("ID");

			// The shell exits at once and leaves a process that holds the output open without writing, which a tree termination of a launch
			// without its own process group doesn't find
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

			// The close terminates nothing, so it returns only because the termination ended the output
			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(Launch.f_GetProcessID()));

				Launch.f_TerminateProcessTree();
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
			DMibExpectTrue(NProcess::NPlatform::fg_Process_IsRunning(EscapeeID));
		};

		DMibTestSuite("Close Terminating Tree With Escapee Holding Output")
		{
			CTestFifo IDFifo("ID");
			CTestFifo OrphanedFifo("Orphaned");

			// The subshell exits at once, so the process it leaves holds the output open without writing and is outside the tree of the launch,
			// which a launch without its own process group doesn't find. The process of the launch runs until the close terminates its tree.
			// The shell tells when the subshell has exited, as the escapee is in the tree until then.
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
			LaunchParams.m_PausedOutputExitCheckInterval = 0.01;

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0)
						kill(EscapeeID, SIGKILL);
				}
			;

			// The close returns only when the launch reaps the process that it terminated, which its output doesn't report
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

			// The process that the shell leaves keeps writing, so the pipe always holds output, which the launch reads without waiting for a
			// consumer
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

			// The close returns only because the read of the output after the termination is bounded
			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);
				DMibAssertTrue(fg_WaitForExitWithoutReaping(Launch.f_GetProcessID()));

				Launch.f_TerminateProcessTree();
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
		};

		DMibTestSuite("Sandboxed Close After The Process Was Reaped")
		{
			CTestFifo IDFifo("ID");
			CTestFifo ExitFifo("Exit");

			// The shell leaves a process in the process group of the launch that holds the output open without writing, and exits when the test
			// tells it to, once the test watches for the reap of that process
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

			// The launch reaps the process and waits for the output that the escapee holds open before it handles the close, which asks to
			// terminate only the process and which the sandbox turns into a termination of the tree
			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_BlockOnExit);

				auto EscapeeLine = IDFifo.f_ReadLine(30.0);
				DMibAssertTrue(EscapeeLine);
				EscapeeID = EscapeeLine->f_Trim().f_ToInt(pid_t(0));
				DMibAssert(EscapeeID, >, 0);

				EscapeeReapWatch = fg_Construct(umint(EscapeeID));

				// The close wakes the launch, which reaps the exited process before it handles the close
				DMibAssertTrue(ExitFifo.f_Signal());
				DMibAssertTrue(fg_WaitForExitWithoutReaping(Launch.f_GetProcessID()));
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);

			// The escapee is in the process group of the launch, which the termination of the tree ends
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

			// The subshell exits at once, so the process it leaves is outside the tree of the launch, which a launch without its own process group
			// doesn't find. That process holds stdin open and reads one byte of it, which tells that the stdin write has begun, and then reads no
			// more, so the write waits for room in the pipe. The shell tells when the subshell has exited, as the escapee is in the tree until then.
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

			// A threaded launch takes stdin only once it has its process, which it reports as launched
			co_await fg_Move(LaunchedPromise.m_Future).f_Timeout(60.0, "Timed out waiting for the launch");

			pid_t EscapeeID = 0;
			auto KillEscapee = g_OnScopeExit / [&]
				{
					if (EscapeeID > 0)
						kill(EscapeeID, SIGKILL);
				}
			;

			// More than any pipe holds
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

			// The destroy terminates the tree, which leaves the escapee holding stdin, and the end of the launch ends the write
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
			// The launch reports a process that a signal ended as general error output before the exit, from the same thread
			for (umint iCase = 0; iCase < 2; ++iCase)
			{
				bool bSignal = iCase == 1;
				DMibTestPath(bSignal ? "Signal Output Callback" : "Exit Callback");

				NStorage::TCSharedPointer<CTestFifo> pIDFifo = fg_Construct("ID");
				NStorage::TCSharedPointer<CTestFifo> pOrphanedFifo = fg_Construct("Orphaned");
				NStorage::TCSharedPointer<CTestFifo> pExitFifo = fg_Construct("Exit");

				// The escapee holds stdin open and reads one byte of it, which tells that the stdin write has begun, and then reads no more, so the
				// write waits for room in the pipe when the shell exits. The shell exits, or kills itself, when the test tells it to.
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
					CProcessLaunch *m_pLaunch = nullptr;
					NThread::CEvent m_LaunchedEvent;
					NThread::CEvent m_ExitedEvent;
				};

				NStorage::TCSharedPointer<CState> pState = fg_Construct();

				// The callbacks run on the launch thread and close stdin, which waits for a write that holds the pipe
				LaunchParams.m_fOnStateChange = [pState](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						if (_State.f_GetTypeID() == EProcessLaunchState_Launched)
							pState->m_LaunchedEvent.f_SetSignaled();
						else if (_State.f_GetTypeID() == EProcessLaunchState_Exited)
						{
							pState->m_pLaunch->f_CloseStdIn();
							pState->m_ExitedEvent.f_SetSignaled();
						}
					}
				;
				LaunchParams.m_fOnOutput = [pState](EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
						if (_OutputType == EProcessLaunchOutputType_GeneralError && _Output.f_StartsWith("Process terminated due to signal"))
							pState->m_pLaunch->f_CloseStdIn();
					}
				;

				NStorage::TCUniquePointer<CProcessLaunch> pLaunch = fg_Construct(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree);
				pState->m_pLaunch = pLaunch.f_Get();

				// A threaded launch takes stdin only once it has its process, which it reports as launched
				DMibAssertFalse(pState->m_LaunchedEvent.f_WaitTimeout(60.0));

				pid_t EscapeeID = 0;
				auto KillEscapee = g_OnScopeExit / [&]
					{
						if (EscapeeID > 0)
							kill(EscapeeID, SIGKILL);
					}
				;

				// More than any pipe holds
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

				// The shell ends while the write waits, and the reap of the shell ends the write before the callbacks close stdin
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
					// The launch thread waits for the write, which closing the launch would wait for too. The detached launch keeps the test process
					// from shutting down, so the runner's timeout ends and reports the run.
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

#ifdef DPlatformFamily_Windows
	void CProcessLaunchFeatures_Tests::f_TestConsoleWithoutWindow()
	{
		DMibTestSuite("Console Without Window") -> NConcurrency::TCFuture<void>
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				if (fg_GetSys()->f_GetEnvironmentVariable("MibTestConsoleRole") == "Wait")
				{
					DMibConOut("Waiting\n");
					NSys::fg_Thread_Sleep(60.0f);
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

			{
				// Stopping a child with its own console requires sending the control event from that console.
				DMibTestPath("Stop");

				NConcurrency::TCActor<CProcessLaunchActor> LaunchActor = fg_Construct();
				auto DestroyLaunchActor = co_await NConcurrency::fg_AsyncDestroy(LaunchActor);

				CProcessLaunchActor::CLaunch Launch(CProcessLaunchParams::fs_LaunchExecutable(CFile::fs_GetProgramPath(), RecursiveLaunchParams, CFile::fs_GetCurrentDirectory(), nullptr));
				Launch.m_Params.m_bCreateNewProcessGroup = true;
				Launch.m_Params.m_bConsoleWithoutWindow = true;
				Launch.m_Params.m_Environment["MibTestConsoleRole"] = "Wait";
				Launch.m_DestructFlags |= EProcessLaunchCloseFlag_TerminateProcessTree;

				NConcurrency::TCPromiseFuturePair<void> WaitingPromise;
				Launch.m_Params.m_fOnOutput = [WaitingPromise = fg_Move(WaitingPromise.m_Promise)](EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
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

				auto LaunchSubscription = co_await LaunchActor(&CProcessLaunchActor::f_Launch, fg_Move(Launch), NConcurrency::fg_CurrentActor());

				co_await fg_Move(WaitingPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the child to start waiting");

				CStopwatch Stopwatch(true);
				co_await LaunchActor(&CProcessLaunchActor::f_StopProcessGroup).f_Timeout(30.0, "Timed out stopping the child");
				co_await fg_Move(ExitedPromise.m_Future).f_Timeout(30.0, "Timed out waiting for the child to exit");
				DMibExpect(Stopwatch.f_GetTime(), <, 30.0);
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
				DMibExpect(Received.m_RunAsUser, ==, fExpected(0x103, Sent.m_RunAsUser, Defaults.m_RunAsUser));
				DMibExpectTrue(Received.m_RunAsUserPassword == fExpected(0x106, Sent.m_RunAsUserPassword, Defaults.m_RunAsUserPassword));
				DMibExpect(Received.m_RunAsGroup, ==, fExpected(0x103, Sent.m_RunAsGroup, Defaults.m_RunAsGroup));
			}
		};
	}

	void CProcessLaunchFeatures_Tests::f_TestRunAs()
	{
		DMibTestSuite(CTestCategory("Run As") << CTestGroup("SuperUser"))
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				DMibConOut("User: {} Group: {}\n", NSys::fg_UserManagement_GetProcessRealUserName(), NSys::fg_UserManagement_GetProcessRealGroupName());
				return;
			}
			CStr RunAsPath = fg_TestGetCurrentPath();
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
