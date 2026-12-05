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
#include <Mib/Process/StdInActor>
#include <Mib/Concurrency/AsyncDestroy>
#include <Mib/Stream/Streams/Vector>

#ifdef DPlatformFamily_Windows
#	include <Windows.h>
#else
#	include <sys/resource.h>
#	include <unistd.h>
#endif

#ifdef DPlatformFamily_macOS
#	include <mach/mach.h>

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
		void f_TestActorUnfinishedLineBound();

#ifndef DPlatformFamily_Windows
		void f_TestCloseTreeHoldingOutput(bool _bForceFork);
		void f_TestMemoryStatistics();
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
			// The shell exits at once, and the background process that ignores SIGTERM keeps the output open
			CProcessLaunchParams LaunchParams = CProcessLaunchParams::fs_LaunchExecutable
				(
					"/bin/sh"
					, {"-c", "trap '' TERM; /bin/sleep 120 & exit 0"}
					, CFile::fs_GetCurrentDirectory()
					, nullptr
				)
			;
			LaunchParams.m_bThreaded = true;
			LaunchParams.m_bForceFork = _bForceFork;
			LaunchParams.m_bCreateNewProcessGroup = true;

			CStopwatch Stopwatch(true);
			{
				CProcessLaunch Launch(LaunchParams, EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_BlockOnExit);
				DMibAssertTrue(fs_WaitForProcessExit(Launch.f_GetProcessID()));

				// Lets the launch thread reap the shell and wait for the end of the output, which is where the close has to reach it
				NSys::fg_Thread_Sleep(1.0f);
			}

			DMibExpect(Stopwatch.f_GetTime(), <, 60.0);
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
			f_TestActorUnfinishedLineBound();
			f_TestPriority(false);
#ifdef DPlatformFamily_Windows
			f_TestConsoleWithoutWindow();
#else
			f_TestLimits(false);
			f_TestCloseTreeHoldingOutput(false);
			f_TestMemoryStatistics();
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
		};
#endif
#ifndef DPlatformFamily_Windows
		f_TestRunAs();
#endif
		f_TestStreamVersions();
	}

	DMibTestRegister(CProcessLaunchFeatures_Tests, Malterlib::Process);
}
