// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Test/Performance>

#include <Mib/Concurrency/ThreadSafeQueue>
#include <Mib/Process/ProxiedProcessLaunch>
#include <Mib/Cryptography/UUID>
#include <Mib/Process/StdIn>
#include <Mib/Encoding/Json>

#include "MalterlibBuild.h"

#ifndef DPlatformFamily_Windows
#	include <sys/stat.h>
#	include <fcntl.h>
#	include <poll.h>
#	include <pthread.h>
#	include <signal.h>
#	include <unistd.h>
#endif

namespace
{
	using namespace NMib::NTest;
	using namespace NMib::NTime;
	using namespace NMib::NAtomic;

#ifndef DPlatformFamily_Windows
	TCAtomic<bool> g_bStdInWriteInterrupted;
	int g_StdInWriteInterruptedPipe[2] = {-1, -1}; // The signal handler wakes the test through this pipe.

	void fg_OnStdInWriteInterrupt(int _Signal)
	{
		g_bStdInWriteInterrupted.f_Store(true);

		if (write(g_StdInWriteInterruptedPipe[1], "x", 1) != 1)
			return;
	}

	bool fg_WaitForInput(int _FileDes, fp64 _Timeout)
	{
		pollfd ToPoll = {};
		ToPoll.fd = _FileDes;
		ToPoll.events = POLLIN;
		return poll(&ToPoll, 1, int((_Timeout * fp64(1000.0)).f_ToIntRound())) == 1;
	}
#endif

	enum EExitResult
	{
		EExitResult_None
		, EExitResult_Exited
		, EExitResult_NotLaunched
	};

	enum EProxyType
	{
		EProxyType_None
		, EProxyType_Proxied
		, EProxyType_ElevatedProxied
	};

	struct CProcessLaunch_Tests : public CTest
	{
		struct CProxiedProcessLaunch
		{
			CProxiedProcessLaunch(NMib::NProcess::CProcessLaunchParams const &_Params, NMib::NProcess::EProcessLaunchCloseFlag _Flag, CProcessLaunch_Tests *_pThis);

			void f_Start();
			NMib::NProcess::EProcessLaunchCloseFlag f_GetCloseFlags() const;
			void f_Close(NMib::NProcess::EProcessLaunchCloseFlag _CloseFlags);
			bool f_IsOpen() const;
			bool f_IsRunning() const;
			void f_SendStdIn(NMib::NStr::CStr const &_Data) const;
			fp64 f_GetRunningTime() const;

			CProcessLaunch_Tests *m_pThis;
			NMib::NStorage::TCUniquePointer<NMib::NProcess::CVirtualProcessLaunch> m_pLaunch;
		};

		template <EProxyType t_ProxyType, typename t_CDummy = void>
		struct TCGetProxiedType
		{
			using CType = NMib::NProcess::CProcessLaunch;
		};

		template <typename t_CDummy>
		struct TCGetProxiedType<EProxyType_Proxied, t_CDummy>
		{
			using CType = CProxiedProcessLaunch;
		};

		template <typename t_CDummy>
		struct TCGetProxiedType<EProxyType_ElevatedProxied, t_CDummy>
		{
			using CType = CProxiedProcessLaunch;
		};

		CProcessLaunch_Tests();

		static NMib::NStr::CStr fs_GetTestPath(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_Test, NMib::NStr::CStr const &_Logger = "Registry");

		auto f_GetLaunchParams(NMib::NStr::CStr const &_TestPath = fg_TestGetCurrentPath(), NMib::NStr::CStr const &_Test = "JustExit", NMib::NStr::CStr const &_Logger = "Registry")
			-> NMib::NProcess::CProcessLaunchParams
		;

		NMib::NProcess::CProxiedLaunchClient &f_GetClient();
		void f_DoProxyServer();
		void f_EnableClientFailure(bool _bFail);

		template <bool tf_bProxied>
		auto f_CreateLaunch(NMib::NProcess::CProcessLaunchParams const &_Params, NMib::NProcess::EProcessLaunchCloseFlag _Flag)
			-> NMib::TCEnableIf<!tf_bProxied, NMib::NStorage::TCUniquePointer<NMib::NProcess::CProcessLaunch>>
		;

		template <bool tf_bProxied>
		auto f_CreateLaunch(NMib::NProcess::CProcessLaunchParams const &_Params, NMib::NProcess::EProcessLaunchCloseFlag _Flag)
			-> NMib::TCEnableIf<tf_bProxied, NMib::NStorage::TCUniquePointer<CProxiedProcessLaunch>>
		;

		template <EProxyType tf_ProxyType>
		void f_TestExecutable(bool _bThreaded, bool _bForceFork);

		template <EProxyType tf_ProxyType>
		void f_TestExecutableFromDll();

		template <EProxyType tf_ProxyType>
		void f_TestPerformance(bool _bThreaded, bool _bForceFork);

		template <EProxyType tf_ProxyType>
		void f_TestDocument();

		void f_TestElevationStdIn();

		template <EProxyType tf_ProxyType>
		void f_TestElevation();

		template <EProxyType tf_ProxyType>
		void f_TestDeElevation();

		template <EProxyType tf_ProxyType>
		void f_TestSandbox();

		template <EProxyType tf_ProxyType>
		void f_TestLimits();

		template <EProxyType tf_ProxyType>
		void f_TestStdOut();

		static NMib::NContainer::CIOByteVector fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType _OutputType);

		template <EProxyType tf_ProxyType>
		void f_TestBinaryOutput();

		template <EProxyType tf_ProxyType>
		void f_TestTextOutputStartingWithNUL();

		template <EProxyType tf_ProxyType>
		void f_TestOutputBeforeStdIn();

		void f_TestInterruptedStdInWrite();

		template <EProxyType tf_ProxyType>
		void f_TestCloseDuringStartup();

		template <EProxyType tf_ProxyType>
		void f_TestWebLaunch();

		template <EProxyType tf_ProxyType>
		void f_TestSimpleURLLaunch();

		template <EProxyType tf_ProxyType>
		void f_TestProxyFailure(bool _bThreaded, bool _bForceFork);

		template <EProxyType tf_ProxyType>
		void f_TestKillSandbox();

		template <EProxyType tf_ProxyType>
		void f_DoAllTests(bool _bForceFork);

		void f_DoTests();

		zuint8 m_ExitCode;

		NMib::NThread::CMutual m_ProxyClientLock;
		NMib::NStorage::TCUniquePointer<NMib::NProcess::CProxiedLaunchClient> m_pProxyClient;

		bool m_bProxyElevation = false;
		bool m_bFailClient = false;

	private:
		NMib::NStr::CStr fp_GetLongOutput();
	};

	CProcessLaunch_Tests::CProxiedProcessLaunch::CProxiedProcessLaunch
		(
			NMib::NProcess::CProcessLaunchParams const &_Params
			, NMib::NProcess::EProcessLaunchCloseFlag _Flag
			, CProcessLaunch_Tests *_pThis
		)
		: m_pThis(_pThis)
	{
		m_pLaunch = m_pThis->f_GetClient().f_GetFactory()(_Params, _Flag);
	}

	void CProcessLaunch_Tests::CProxiedProcessLaunch::f_Start()
	{
	}

	NMib::NProcess::EProcessLaunchCloseFlag CProcessLaunch_Tests::CProxiedProcessLaunch::f_GetCloseFlags() const
	{
		return m_pLaunch->f_GetCloseFlags();
	}

	void CProcessLaunch_Tests::CProxiedProcessLaunch::f_Close(NMib::NProcess::EProcessLaunchCloseFlag _CloseFlags)
	{
		return m_pLaunch->f_Close(_CloseFlags);
	}

	bool CProcessLaunch_Tests::CProxiedProcessLaunch::f_IsOpen() const
	{
		return m_pLaunch->f_IsOpen();
	}

	bool CProcessLaunch_Tests::CProxiedProcessLaunch::f_IsRunning() const
	{
		return m_pLaunch->f_IsRunning();
	}

	void CProcessLaunch_Tests::CProxiedProcessLaunch::f_SendStdIn(NMib::NStr::CStr const &_Data) const
	{
		return m_pLaunch->f_SendStdIn(_Data);
	}

	fp64 CProcessLaunch_Tests::CProxiedProcessLaunch::f_GetRunningTime() const
	{
		return m_pLaunch->f_GetRunningTime();
	}

	CProcessLaunch_Tests::CProcessLaunch_Tests()
	{
	}

	NMib::NStr::CStr CProcessLaunch_Tests::fs_GetTestPath(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_Test, NMib::NStr::CStr const &_Logger)
	{
		NMib::NContainer::TCVector<NMib::NStr::CStr> Ret;
		if (_Test.f_IsEmpty())
			Ret = {"--test", _TestPath, "--logger", _Logger, "--filter-results", "[\"All\"]", "--process-recursive"};
		else
			Ret = {"--test", _TestPath / _Test, "--logger", _Logger, "--filter-results", "[\"All\"]", "--process-recursive"};

		auto Groups = NMib::NTest::fg_TestGetCurrentGroups();

		if (!Groups.f_IsEmpty())
		{
			Ret.f_Insert("--groups");

			NMib::NEncoding::CJsonSorted Json = NMib::NEncoding::EJsonType_Array;
			for (auto iGroup = Groups.f_GetIterator(); iGroup; ++iGroup)
				Json.f_Insert(iGroup.f_GetKey());
			Ret.f_Insert(Json.f_ToString(nullptr));
		}

		return NMib::NProcess::CProcessLaunchParams::fs_GetParams(Ret);
	}

	auto CProcessLaunch_Tests::f_GetLaunchParams(NMib::NStr::CStr const &_TestPath, NMib::NStr::CStr const &_Test, NMib::NStr::CStr const &_Logger) -> NMib::NProcess::CProcessLaunchParams
	{
		NMib::NProcess::CProcessLaunchParams Params;
		Params.m_Target = NMib::NFile::CFile::fs_GetProgramPath();

		if (_Test == "JustExit")
			Params.m_Parameters = NMib::NStr::CStr::CFormat("--std-out-exit {}") << m_ExitCode.f_Get();
		else
			Params.m_Parameters = fs_GetTestPath(_TestPath, _Test, _Logger);
		return Params;
	}

	NMib::NProcess::CProxiedLaunchClient &CProcessLaunch_Tests::f_GetClient()
	{
		DMibLock(m_ProxyClientLock);
		if (m_pProxyClient)
			return *m_pProxyClient;

		NMib::NProcess::CProcessLaunchParams Params;
		Params.m_Target = NMib::NFile::CFile::fs_GetProgramPath();
		if (m_bProxyElevation && NMib::NProcess::CProcessLaunch::fs_GetElevation() == NMib::NProcess::EProcessElevation_IsNotElevated)
			Params.m_Elevation = NMib::NProcess::EProcessLaunchElevation_Elevate;

		if (!m_bFailClient)
			Params.m_Parameters = "--test Malterlib/Process/ProcessLaunch/ProxyServer --logger Null --process-recursive";
		else
			Params.m_Parameters = "--DoesNotExist";

		Params.m_bStdOutPID = true;

		m_pProxyClient = NMib::fg_Construct
			(
				Params
				, [](NMib::NStr::CStr const &_Error)
				{
					if (_Error.f_Find("Did you mean any of the following"))
						return; // Normal part of test

					DMibConErrOut("Proxy Client Error:\n{}", _Error);
				}
			)
		;

		return *m_pProxyClient;
	}

	void CProcessLaunch_Tests::f_DoProxyServer()
	{
		if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
		{
			DMibTestSuite("ProxyServer")
			{
				NMib::NProcess::CProxiedLaunchServer Server;
			};
		}
	}

	void CProcessLaunch_Tests::f_EnableClientFailure(bool _bFail)
	{
		m_bFailClient = _bFail;

		DMibLock(m_ProxyClientLock);
		m_pProxyClient = nullptr;
	}

	template <bool tf_bProxied>
	auto CProcessLaunch_Tests::f_CreateLaunch(NMib::NProcess::CProcessLaunchParams const &_Params, NMib::NProcess::EProcessLaunchCloseFlag _Flag)
		-> NMib::TCEnableIf<!tf_bProxied, NMib::NStorage::TCUniquePointer<NMib::NProcess::CProcessLaunch>>
	{
		return NMib::fg_Construct(_Params, _Flag);
	}

	template <bool tf_bProxied>
	auto CProcessLaunch_Tests::f_CreateLaunch(NMib::NProcess::CProcessLaunchParams const &_Params, NMib::NProcess::EProcessLaunchCloseFlag _Flag)
		-> NMib::TCEnableIf<tf_bProxied, NMib::NStorage::TCUniquePointer<CProxiedProcessLaunch>>
	{
		return NMib::fg_Construct(_Params, _Flag, this);
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestExecutable(bool _bThreaded, bool _bForceFork)
	{
		DMibTestSuite((_bThreaded ? "Executable" : "Executable non threaded"))
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
			}
			else
			{
				using namespace NMib::NStr;

				CStr ProxyType;
				switch (tf_ProxyType)
				{
				case EProxyType_None: ProxyType = "N"; break;
				case EProxyType_Proxied: ProxyType = "P"; break;
				case EProxyType_ElevatedProxied: ProxyType = "E"; break;
				}

				CStr WorkingDirectory
					= NMib::NFile::CFile::fs_GetProgramDirectory() / ("ProcessWorkingDir{}{}{}_{}"_f << (_bThreaded ? "T" : "") << (_bForceFork ? "F" : "") << ProxyType << m_ExitCode)
				;

				fg_TestAddCleanupPath(WorkingDirectory);

				NMib::NFile::CFile::fs_CreateDirectory(WorkingDirectory);

				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				CStr StdOut;
				NMib::NThread::CMutual Lock;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams();
				Params.m_bThreaded = _bThreaded;
				Params.m_bForceFork = _bForceFork;
				Params.m_WorkingDirectory = WorkingDirectory;

				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				;

				Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, CStr const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
							StdOut += _Output;
						else
							DMibConErrOut("Unexpected output: {}\r\n", _Output);
					}
				;
				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				{
					DMibTestPath("Block on exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(StdOut.f_Find("Footer") >= 0));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
				}

				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					StdOut.f_Clear();
				}

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				while (Exited.f_Load() == EExitResult_None)
					NMib::NSys::fg_Thread_SmallestSleep();
				{
					DMibLock(Lock);

					DMibTestPath("Wait for exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(StdOut.f_Find("Footer") >= 0));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
				}

				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					StdOut.f_Clear();
				}

				NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

				Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
					{
						DispatchQueue.f_Push(_fToDispatch);
					}
				;

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				while (Exited.f_Load() == EExitResult_None)
				{
					NMib::NSys::fg_Thread_SmallestSleep();
					while (auto QueueEntry = DispatchQueue.f_Pop())
						(*QueueEntry)();
				}
				{
					DMibLock(Lock);
					DMibTestPath("Wait for exit with dispatch");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(StdOut.f_Find("Footer") >= 0));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestExecutableFromDll()
	{
#if !defined(DMibSanitizerEnabled_Thread) && !defined(DCompiler_MSVC_Workaround_DllsBroken)
		// tsan does not currently support unloading dlls
		DMibTestSuite("Executable from dll")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
			}
			else
			{
				NMib::NStr::CStr DllPath = NMib::NStr::CStr("Test_Malterlib_Helper_Process") + NMib::NFile::CFile::fs_GetDllExtension();
#	ifdef DPlatformFamily_Linux
				DllPath = NMib::NFile::CFile::fs_AppendPath(NMib::NFile::CFile::fs_GetProgramDirectory(), DllPath);
#	endif

				for (umint iLoad = 0; iLoad < 10; ++iLoad)
				{
					void *pDll = NMib::NSys::fg_LoadLibrary(DllPath);

					DMibTest(DMibExpr(pDll))(ETest_FailAndStop)(ETestFlag_Aggregated);

					uint32 (calling_convention_c *fLaunchInDll)(ch8 const *_pProgram, ch8 const *_pParams) = nullptr;

					(void * &)fLaunchInDll = NMib::NSys::fg_GetLibrarySymbol(pDll, "fg_Launch");
					DMibTest(DMibExpr(fLaunchInDll))(ETest_FailAndStop)(ETestFlag_Aggregated);

					NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams();

					[[maybe_unused]] uint32 LaunchResult = fLaunchInDll(Params.m_Target, Params.m_Parameters);

					NMib::NSys::fg_FreeLibrary(pDll);
				}
			}
		};
#endif
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestPerformance(bool _bThreaded, bool _bForceFork)
	{
		DMibTestSuite(CTestCategory(_bThreaded ? "Performance" : "Performance non threaded") << CTestGroup("Performance"))
		{
			TCAtomic<EExitResult> Exited = EExitResult_None;
			TCAtomic<uint32> ExitCode = 66;
			NMib::NStr::CStr StdOut;
			NMib::NProcess::CProcessLaunchParams Params;
			NMib::NThread::CMutual Lock;

#ifdef DPlatformFamily_Windows
			Params.m_Target = NMib::NFile::CFile::fs_GetProgramPath();
#else
			Params.m_Target = NMib::NFile::CFile::fs_GetProgramDirectory() / "MalterlibHelper";
#endif
			Params.m_Parameters = NMib::NStr::CStr::CFormat("--just-exit {}") << m_ExitCode.f_Get();
			Params.m_bThreaded = _bThreaded;
			Params.m_bForceFork = _bForceFork;

			Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					DMibLock(Lock);
					switch (_State.f_GetTypeID())
					{
					case NMib::NProcess::EProcessLaunchState_Exited:
						{
							ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
							Exited = EExitResult_Exited;
						}
						break;
					case NMib::NProcess::EProcessLaunchState_LaunchFailed:
						{
							Exited = EExitResult_NotLaunched;
							DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
						}
						break;
					case NMib::NProcess::EProcessLaunchState_Launched: break;
					}
				}
			;

			Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					DMibLock(Lock);
					if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
						StdOut += _Output;
					else
						DMibConErrOut("Unexpected output: {}\r\n", _Output);
				}
			;
			CTestPerformanceMeasure MalterlibTime("Malterlib");

			umint nTests = 256 + 1;
			umint nLoops = 1;

			for (umint iTest = 0; iTest < nTests; ++iTest)
			{
				MalterlibTime.f_Start();
				for (umint iLoop = 0; iLoop < nLoops; ++iLoop)
				{
					Exited = EExitResult_None;
					ExitCode = 66;
					{
						DMibLock(Lock);
						StdOut.f_Clear();
					}
					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
						if (!_bThreaded)
							pLauncher->f_Start();
					}

					{
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited))(ETestFlag_Aggregated);
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()))(ETestFlag_Aggregated);
					}
				}
				MalterlibTime.f_Stop(nLoops);
			}

			CTestPerformance PerfTest(1.0);
			PerfTest.f_Add(MalterlibTime);
			DMibTest(DMibExpr(PerfTest));
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestDocument()
	{
		DMibTestSuite("Document")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				NMib::NSys::fg_Thread_Sleep(0.01f);
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());

				NMib::NStr::CStr ExtraData = fg_TestGetExtraData();
				aint iProtocol = ExtraData.f_Find("://");
				if (iProtocol >= 0)
					ExtraData = ExtraData.f_Extract(iProtocol + 3);

				NMib::NFile::CFile::fs_CreateDirectory(NMib::NFile::CFile::fs_GetPath(ExtraData));
				NMib::NFile::CFile File;
				File.f_Open(ExtraData, NMib::NFile::EFileOpen_Write | NMib::NFile::EFileOpen_ShareAll);
			}
			else
			{
#ifdef DPlatformFamily_Windows
				NMib::NStr::CStr URLTest = NMib::NCryptography::fg_GetHashedUuidString
					(
						fg_TestGetCurrentPath()
						, NMib::NCryptography::CUniversallyUniqueIdentifier("{3CD79DA2-0245-4662-A4E2-153B32B8FCE2}")
					)
				;
#else
				NMib::NStr::CStr URLTest;
#endif
				NMib::NStr::CStr URLHandler = DLaunchableScheme + URLTest;
				URLHandler = URLHandler.f_LowerCase();

#ifdef DPlatformFamily_Windows
				NMib::NProcess::CProcessLaunch::fs_RegisterURLHandler
					(
						URLHandler
						, NMib::NFile::CFile::fs_GetProgramPath()
						, NMib::NProcess::CProcessLaunchParams::fs_GetParams
						(
							{
								"--test"
								, fg_TestGetCurrentPath()
								, "--logger"
								, "Registry"
								, "--filter-results"
								, "[\"All\"]"
								, "--process-recursive"
								, "--extra-data"
							}
						)
						+ " \"%1\""
					)
				;
				auto Cleanup = NMib::fg_OnScopeExit
					(
						[&]()
						{
							NMib::NProcess::CProcessLaunch::fs_DeRegisterURLHandler(URLHandler);
						}
					)
				;
#endif

				{
					NMib::NStr::CStr TestFilePath = NMib::NFile::CFile::fs_GetProgramDirectory() + "/" DLaunchableScheme + URLTest + "_Handled.txt";
					if (NMib::NFile::CFile::fs_FileExists(TestFilePath))
						NMib::NFile::CFile::fs_DeleteFile(TestFilePath);

					NMib::NThread::CMutual Lock;
					TCAtomic<EExitResult> Exited = EExitResult_None;
					TCAtomic<uint32> ExitCode = 66;
					NMib::NProcess::CProcessLaunchParams Params;
					NMib::NStr::CStr LaunchError;

					Params.m_LaunchType = NMib::NProcess::EProcessLaunchType_Document;
					Params.m_Target = URLHandler + "://" + TestFilePath;
					Params.m_bShowLaunched = false;
					NMib::NStr::CStr Output;
					Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							DMibLock(Lock);
							Output += _Output;
						}
					;

					Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							DMibLock(Lock);
							switch (_State.f_GetTypeID())
							{
							case NMib::NProcess::EProcessLaunchState_Launched:
								{
									void *pProcess = _State.f_Get<NMib::NProcess::EProcessLaunchState_Launched>();
									if (!pProcess)
									{
										if (ExitCode == 66)
											ExitCode = m_ExitCode.f_Get();
									}
								}
								break;
							case NMib::NProcess::EProcessLaunchState_Exited:
								{
									ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
									Exited = EExitResult_Exited;
								}
								break;
							case NMib::NProcess::EProcessLaunchState_LaunchFailed:
								{
									Exited = EExitResult_NotLaunched;
									LaunchError = _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>();
								}
								break;
							}
						}
					;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}

					{
						DMibLock(Lock);
						DMibTestPath("Block on exit");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(LaunchError) == DMibExpr(""));
						DMibTest(DMibExpr(Output) == DMibExpr(""));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(NMib::NFile::CFile::fs_FileExists(TestFilePath)));
					}

					if (NMib::NFile::CFile::fs_FileExists(TestFilePath))
						NMib::NFile::CFile::fs_DeleteFile(TestFilePath);

					Exited = EExitResult_None;
					ExitCode = 66;
					{
						DMibLock(Lock);
						Output.f_Clear();
						LaunchError.f_Clear();
					}

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
						NMib::NSys::fg_Thread_SmallestSleep();
					{
						DMibLock(Lock);
						DMibTestPath("Wait for exit");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(LaunchError) == DMibExpr(""));
						DMibTest(DMibExpr(Output) == DMibExpr(""));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(NMib::NFile::CFile::fs_FileExists(TestFilePath)));
					}

					Exited = EExitResult_None;
					ExitCode = 66;
					{
						DMibLock(Lock);
						LaunchError.f_Clear();
					}

					NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

					Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
						{
							DispatchQueue.f_Push(_fToDispatch);
						}
					;

					if (NMib::NFile::CFile::fs_FileExists(TestFilePath))
						NMib::NFile::CFile::fs_DeleteFile(TestFilePath);

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
					{
						NMib::NSys::fg_Thread_SmallestSleep();
						while (auto QueueEntry = DispatchQueue.f_Pop())
							(*QueueEntry)();
					}
					{
						DMibLock(Lock);
						DMibTestPath("Wait for exit with dispatch");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(LaunchError) == DMibExpr(""));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(NMib::NFile::CFile::fs_FileExists(TestFilePath)));
					}
				}
			}
		};
	}

	void CProcessLaunch_Tests::f_TestElevationStdIn()
	{
		DMibTestSuite(NMib::NTest::CTestCategory("ElevationStdIn") << NMib::NTest::CTestGroup("Manual"))
		{
			// This has to be enabled manually as you need to press the button to allow elevation
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				if
				(
					NMib::NProcess::CProcessLaunch::fs_GetElevation() != NMib::NProcess::EProcessElevation_IsElevated
					&& NMib::NProcess::CProcessLaunch::fs_GetElevation() != NMib::NProcess::EProcessElevation_IsRoot
				)
				{
					DMibConErrOutRaw("Not elevated");
				}

				DMibConErrOutRaw("Test stderr");
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());

				NMib::NStr::CStr Input;
				NMib::NThread::CEvent Event;

				NMib::NProcess::CStdInReaderParams Params = NMib::NProcess::CStdInReaderParams::fs_Create
					(
						[&](NMib::NProcess::EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
						{
							Input += _Input;

							if (_Input.f_FindChar('\n') > -1)
								Event.f_SetSignaled();
						}
					)
				;

				NMib::NProcess::CStdInReader Reader(NMib::fg_Move(Params));

				if (Event.f_WaitTimeout(10.0))
					DMibConOut("Timed out waiting for std input. Current input: {}", Input);
				else
					DMibConOutRaw(Input);
			}
			else
			{
				if (NMib::NProcess::CProcessLaunch::fs_GetElevation() == NMib::NProcess::EProcessElevation_IsNotElevated)
				{
					NMib::NProcess::CProcessLaunch *pLauncher = nullptr;
					NMib::NStr::CStr RandomString = NMib::NCryptography::fg_GetRandomUuidString() + NMib::NStr::CWStr(str_utf16("日本語"));

					NMib::NThread::CMutual Lock;
					TCAtomic<EExitResult> Exited = EExitResult_None;
					TCAtomic<uint32> ExitCode = 66;
					NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "", "Null");
					Params.m_bShowLaunched = false;
					Params.m_Elevation = NMib::NProcess::EProcessLaunchElevation_Elevate;
					Params.m_bStdOutPID = true;
					Params.m_Prompt = "You need to elevate to run the elevation tests.\"This is quoted\"\nSecond line";

					Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							DMibLock(Lock);
							switch (_State.f_GetTypeID())
							{
							case NMib::NProcess::EProcessLaunchState_Launched:
								{
									pLauncher->f_SendStdIn(RandomString);
									pLauncher->f_SendStdIn("\n");
								}
								break;
							case NMib::NProcess::EProcessLaunchState_Exited:
								{
									ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
									Exited = EExitResult_Exited;
								}
								break;
							case NMib::NProcess::EProcessLaunchState_LaunchFailed:
								{
									Exited = EExitResult_NotLaunched;
									DMibConOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
								}
								break;
							}
						}
					;

					NMib::NStr::CStr StdErr;
					NMib::NStr::CStr StdOut;

					Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							DMibLock(Lock);
							if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdErr)
								StdErr += _Output;
							else if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
								StdOut += _Output;
						}
					;

					{
						NMib::NProcess::CProcessLaunch Launcher(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
						{
							DMibLock(Lock);
							pLauncher = &Launcher;
						}
					}

					{
						DMibLock(Lock);
						DMibTestPath("Block on exit");
						StdOut = StdOut.f_Trim();
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(StdErr) == DMibExpr("Test stderr"));
						DMibTest(DMibExpr(StdOut) == DMibExpr(RandomString));
					}
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestElevation()
	{
		DMibTestSuite(NMib::NTest::CTestCategory("Elevation") << NMib::NTest::CTestGroup("Manual"))
		{
			// This has to be enabled manually as you need to press the button to allow elevation
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				if
				(
					NMib::NProcess::CProcessLaunch::fs_GetElevation() != NMib::NProcess::EProcessElevation_IsElevated
					&& NMib::NProcess::CProcessLaunch::fs_GetElevation() != NMib::NProcess::EProcessElevation_IsRoot
				)
				{
					DMibConErrOutRaw("Not elevated");
				}

				DMibConOutRaw("Test stdout");
				DMibConErrOutRaw("Test stderr");
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
			}
			else
			{
#ifdef DPlatformFamily_Linux
				if (NMib::NProcess::CProcessLaunch::fs_GetElevation() == NMib::NProcess::EProcessElevation_IsNotElevated && tf_ProxyType != EProxyType_ElevatedProxied)
#else
				if (NMib::NProcess::CProcessLaunch::fs_GetElevation() == NMib::NProcess::EProcessElevation_IsNotElevated)
#endif
				{
					NMib::NThread::CMutual Lock;
					TCAtomic<EExitResult> Exited = EExitResult_None;
					TCAtomic<uint32> ExitCode = 66;
					NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "", "Null");
					Params.m_bShowLaunched = false;
					Params.m_Elevation = NMib::NProcess::EProcessLaunchElevation_Elevate;
					Params.m_bStdOutPID = true;
					Params.m_Prompt = "You need to elevate to run the elevation tests.\"This is quoted\"\nSecond line";

					Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							DMibLock(Lock);
							switch (_State.f_GetTypeID())
							{
							case NMib::NProcess::EProcessLaunchState_Exited:
								{
									ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
									Exited = EExitResult_Exited;
								}
								break;
							case NMib::NProcess::EProcessLaunchState_LaunchFailed:
								{
									Exited = EExitResult_NotLaunched;
									//DMibTrace("Launch failed error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
								}
								break;
							case NMib::NProcess::EProcessLaunchState_Launched: break;
							}
						}
					;

					NMib::NStr::CStr StdErr;
					NMib::NStr::CStr StdOut;

					Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							DMibLock(Lock);
							if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdErr)
								StdErr += _Output;
							else if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
								StdOut += _Output;
						}
					;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}

					{
						DMibLock(Lock);
						DMibTestPath("Block on exit");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(StdErr) == DMibExpr("Test stderr"));
						DMibTest(DMibExpr(StdOut) == DMibExpr("Test stdout"));
					}

					{
						DMibLock(Lock);
						StdErr = NMib::NStr::CStr();
						StdOut = NMib::NStr::CStr();
					}
					Exited = EExitResult_None;
					ExitCode = 66;
					NMib::NStr::CStr OldTarget = Params.m_Target;
					Params.m_Target = "/Blah";

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}

					{
						DMibLock(Lock);
						DMibTestPath("Non existing target");
#ifdef DPlatformFamily_Linux
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(127));
						DMibTest(DMibExpr(StdErr.f_Trim()) == DMibExpr("Error accessing /Blah: No such file or directory"));
						DMibTest(DMibExpr(StdOut) == DMibExpr(""));
#else
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_NotLaunched));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(66));
						DMibTest(DMibExpr(StdErr) == DMibExpr(""));
						DMibTest(DMibExpr(StdOut) == DMibExpr(""));
#endif
					}

					{
						DMibLock(Lock);
						StdErr = NMib::NStr::CStr();
						StdOut = NMib::NStr::CStr();
					}
					Exited = EExitResult_None;
					ExitCode = 66;
					Params.m_Target = OldTarget;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
						NMib::NSys::fg_Thread_SmallestSleep();
					{
						DMibLock(Lock);
						DMibTestPath("Wait for exit");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(StdErr) == DMibExpr("Test stderr"));
						DMibTest(DMibExpr(StdOut) == DMibExpr("Test stdout"));
					}

					{
						DMibLock(Lock);
						StdErr = NMib::NStr::CStr();
						StdOut = NMib::NStr::CStr();
					}
					Exited = EExitResult_None;
					ExitCode = 66;

					NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

					Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
						{
							DispatchQueue.f_Push(_fToDispatch);
						}
					;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
					{
						NMib::NSys::fg_Thread_SmallestSleep();
						while (auto QueueEntry = DispatchQueue.f_Pop())
							(*QueueEntry)();
					}
					{
						DMibLock(Lock);
						DMibTestPath("Wait for exit with dispatch");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						DMibTest(DMibExpr(StdErr) == DMibExpr("Test stderr"));
						DMibTest(DMibExpr(StdOut) == DMibExpr("Test stdout"));
					}
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestDeElevation()
	{
#ifndef DPlatformFamily_Windows
		return;
#endif
		DMibTestSuite(NMib::NTest::CTestCategory("De-elevation") << NMib::NTest::CTestGroup("Manual"))
		{
			// This has to be enabled manually as you need to press the button to allow elevation
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				NMib::NStr::CStr TestPath = fg_TestGetCurrentPath();

				NMib::NThread::CMutual Lock;
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(TestPath);
				Params.m_bShowLaunched = false;
				Params.m_Elevation = NMib::NProcess::EProcessLaunchElevation_DeElevate;
				Params.m_Parameters = fs_GetTestPath(TestPath, "CheckElevation");
				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				;

				DMibTestSuite("CheckElevation")
				{
					DMibTest(DMibExpr(NMib::NProcess::CProcessLaunch::fs_GetElevation()) == DMibExpr(NMib::NProcess::EProcessElevation_IsNotElevated));
				};

				DMibTestSuite("Block on exit")
				{
					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
				};

				DMibTestSuite("Wait for exit")
				{
					Exited = EExitResult_None;
					ExitCode = 66;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
						NMib::NSys::fg_Thread_SmallestSleep();
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
				};

				DMibTestSuite("Wait for exit with dispatch")
				{
					Exited = EExitResult_None;
					ExitCode = 66;

					NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

					Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
						{
							DispatchQueue.f_Push(_fToDispatch);
						}
					;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					}

					while (Exited.f_Load() == EExitResult_None)
					{
						NMib::NSys::fg_Thread_SmallestSleep();
						while (auto QueueEntry = DispatchQueue.f_Pop())
							(*QueueEntry)();
					}
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
				};
			}
			else
			{
				NMib::NStr::CStr TestPath = fg_TestGetCurrentPath();
				DMibTestSuite("RunTest")
				{
					if (NMib::NProcess::CProcessLaunch::fs_GetElevation() == NMib::NProcess::EProcessElevation_IsNotElevated)
					{
						NMib::NThread::CMutual Lock;
						TCAtomic<EExitResult> Exited = EExitResult_None;
						TCAtomic<uint32> ExitCode = 66;
						NMib::NProcess::CProcessLaunchParams Params = CProcessLaunch_Tests::f_GetLaunchParams(TestPath);
						Params.m_bShowLaunched = false;
						Params.m_Elevation = NMib::NProcess::EProcessLaunchElevation_Elevate;

						Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
							{
								DMibLock(Lock);
								switch (_State.f_GetTypeID())
								{
								case NMib::NProcess::EProcessLaunchState_Exited:
									{
										ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
										Exited = EExitResult_Exited;
									}
									break;
								case NMib::NProcess::EProcessLaunchState_LaunchFailed:
									{
										Exited = EExitResult_NotLaunched;
										DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
									}
									break;
								case NMib::NProcess::EProcessLaunchState_Launched: break;
								}
							}
						;

						{
							Params.m_Parameters = CProcessLaunch_Tests::fs_GetTestPath(TestPath, "Block on exit");
							auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
						}

						{
							DMibTestPath("Block on exit");
							DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
							DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						}

						Exited = EExitResult_None;
						ExitCode = 66;

						{
							Params.m_Parameters = CProcessLaunch_Tests::fs_GetTestPath(TestPath, "Wait for exit");
							auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
						}

						while (Exited.f_Load() == EExitResult_None)
							NMib::NSys::fg_Thread_SmallestSleep();
						{
							DMibTestPath("Wait for exit");
							DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
							DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						}

						Exited = EExitResult_None;
						ExitCode = 66;

						NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

						Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
							{
								DispatchQueue.f_Push(_fToDispatch);
							}
						;

						{
							Params.m_Parameters = CProcessLaunch_Tests::fs_GetTestPath(TestPath, "Wait for exit with dispatch");
							auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
						}

						while (Exited.f_Load() == EExitResult_None)
						{
							NMib::NSys::fg_Thread_SmallestSleep();
							while (auto QueueEntry = DispatchQueue.f_Pop())
								(*QueueEntry)();
						}
						{
							DMibTestPath("Wait for exit with dispatch");
							DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
							DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
						}
					}
				};
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestSandbox()
	{
		DMibTestSuite("Sandbox")
		{
			if (!NMib::NFile::CFile::fs_FileExists(NMib::NFile::CFile::fs_GetProgramDirectory() / "MalterlibSandbox_x64.dll"))
				return;

#ifdef DPlatformFamily_Windows
			NMib::NStr::CStr Sandbox = "X:";
#else
			NMib::NStr::CStr Sandbox = "/";
#endif
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
#ifdef DPlatformFamily_Windows
				NMib::NStr::CStr File = NMib::NStr::CStr("X:/TestFile.txt");
#else
				NMib::NStr::CStr File = NMib::NStr::CStr("/TestFile.txt");
#endif
				bool bExists = NMib::NFile::CFile::fs_FileExists(File);
				DMibTest(DMibExpr(bExists));
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
			}
			else
			{
				{
					NMib::NThread::CMutual Lock;
					TCAtomic<EExitResult> Exited = EExitResult_None;
					TCAtomic<uint32> ExitCode = 66;
					NMib::NStr::CStr StdOut;
					NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams();

					Params.m_Parameters = NMib::NProcess::CProcessLaunchParams::fs_GetParams
						(
							{
								"--test"
								, fg_TestGetCurrentPath()
								, "--logger"
								, "Registry"
								, "--filter-results"
								, "[\"All\"]"
								, "--process-recursive"
							}
						)
					;

					NMib::NStr::CStr SandboxPath = NMib::NFile::CFile::fs_GetProgramDirectory() + "/SandboxTest";
					NMib::NStr::CStr SandboxFile = SandboxPath + "/TestFile.txt";
					NMib::NFile::CFile::fs_CreateDirectory(SandboxPath);
					{
						NMib::NFile::CFile File;
						File.f_Open(SandboxFile, NMib::NFile::EFileOpen_Write);
					}

					Params.m_bSandboxed = true;
#ifdef DPlatformFamily_Windows
					Params.m_SandboxRoots["X:"] = SandboxPath;
#else
					Params.m_SandboxRoots[NMib::NStr::CStr()] = SandboxPath;
#endif

					//Params.
					Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							DMibLock(Lock);
							switch (_State.f_GetTypeID())
							{
							case NMib::NProcess::EProcessLaunchState_Exited:
								{
									ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
									Exited = EExitResult_Exited;
								}
								break;
							case NMib::NProcess::EProcessLaunchState_LaunchFailed:
								{
									Exited = EExitResult_NotLaunched;
									DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
								}
								break;
							case NMib::NProcess::EProcessLaunchState_Launched: break;
							}
						}
					;

					Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							DMibLock(Lock);
							if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
								StdOut += _Output;
							else
								DMibConErrOut("Unexpected output: {}\r\n", _Output);
						}
					;

					{
						auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}

					{
						DMibTestPath("Block on exit");
						DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
						DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
					}
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestLimits()
	{
		if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
		{
			DMibTestSuite("Limits")
			{
				try
				{
					NMib::NSys::fg_Thread_SetPriority(NMib::NSys::fg_Thread_GetCurrent(), NMib::EExecutionPriority_Lowest);
				}
				catch (NMib::NException::CException const &)
				{
				}

				NMib::NTime::CStopwatch Stopwatch;
				Stopwatch.f_Start();
				// Block for 1 seconds
				while (Stopwatch.f_GetTime() < 1.0)
					;

				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
			};
		}
		else
		{
			DMibTestSuite("Limits")
			{
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NStr::CStr StdOut;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
				Params.m_bThreaded = true;
				NMib::NThread::CMutual Lock;
				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				;

				umint nCores = NMib::NSys::fg_Thread_GetVirtualCores();
				Params.m_LaunchPriority = NMib::EExecutionPriority_Lowest;
				Params.m_CPUUsage = NMib::fg_Max(fp64(nCores) - 2.0, fp64(1.0)) / fp64(nCores);
				//Params.m_CPUUsage = fp64(1.0) / fp64(nCores);
				//Params.m_CPUUsage = 0.5;
				Params.m_ProcessGroup = "LimitsTest";

				Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
							StdOut += _Output;
						else
							DMibConErrOut("Unexpected output: {}\r\n", _Output);
					}
				;
				{
					umint nLaunches = NMib::fg_Min(nCores * 16, 64u);
					NMib::NContainer::TCVector<NMib::NStorage::TCUniquePointer<typename TCGetProxiedType<tf_ProxyType>::CType>> Launches;
					for (umint iLaunch = 0; iLaunch < nLaunches; ++iLaunch)
						Launches.f_Insert(f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit));
				}

				{
					DMibLock(Lock);
					DMibTestPath("Block on exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(StdOut.f_Find("Footer") >= 0));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
				}
			};
		}
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestStdOut()
	{
		DMibTestSuite("StdOut")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				DMibConErrOutRaw(fp_GetLongOutput());
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
			}
			else
			{
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NStr::CStr StdOut;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
				Params.m_Parameters = fs_GetTestPath(fg_TestGetCurrentPath(), "", "Null");

				Params.m_bThreaded = true;
				NMib::NThread::CMutual Lock;
				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Launched:
							{
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						}
					}
				;

				Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdErr)
							StdOut += _Output;
						else
							DMibConErrOut("Unexpected output: {}\n", _Output);
					}
				;
				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
				}

				{
					DMibLock(Lock);
					DMibTestPath("Block on exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(StdOut == fp_GetLongOutput()));
#if 0
					if (StdOut != fp_GetLongOutput())
					{
						NMib::NFile::CFile::fs_WriteStringToFile(NMib::NStr::CStr("/Temp/Actual.txt"), StdOut);
						NMib::NFile::CFile::fs_WriteStringToFile(NMib::NStr::CStr("/Temp/Expected.txt"), fp_GetLongOutput());
					}
#endif
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(m_ExitCode.f_Get()));
				}
			}
		};
	}

	NMib::NContainer::CIOByteVector CProcessLaunch_Tests::fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType _OutputType)
	{
		NMib::NContainer::CIOByteVector Output;
		if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
		{
			for (umint iByte = 0; iByte < 256; ++iByte)
				Output.f_Insert(uint8(iByte));
		}
		else
			Output.f_Insert((uint8 const *)"\0err\xff", 5);

		return Output;
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestBinaryOutput()
	{
		DMibTestSuite("Binary Output")
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				NMib::NSys::fg_ConsoleOutputBinary(fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType_StdOut));
				NMib::NSys::fg_ConsoleErrorOutputBinary(fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType_StdErr));
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
			}
			else
			{
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NContainer::CIOByteVector StdOut;
				NMib::NContainer::CIOByteVector StdErr;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
				Params.m_Parameters = fs_GetTestPath(fg_TestGetCurrentPath(), "", "Null");

				Params.m_bThreaded = true;
				NMib::NThread::CMutual Lock;
				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						}
					}
				;

				Params.m_fOnOutputBinary = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NContainer::CIOByteVector const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
							StdOut.f_Insert(_Output);
						else
							StdErr.f_Insert(_Output);
					}
				;

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
				}

				DMibLock(Lock);
				DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
				DMibExpect(StdOut, ==, fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType_StdOut));
				DMibExpect(StdErr, ==, fs_GetBinaryOutput(NMib::NProcess::EProcessLaunchOutputType_StdErr));
				DMibExpect(ExitCode.f_Load(), ==, m_ExitCode.f_Get());
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestTextOutputStartingWithNUL()
	{
		DMibTestSuite("Text Output Starting With NUL")
		{
			// Start each stream with NUL so the first read encounters it regardless of how the pipe splits the data.
			static constexpr ch8 c_StdOut[] = "\0out\0after NUL\n";
			static constexpr ch8 c_StdErr[] = "\0err";
			NMib::NContainer::CIOByteVector ExpectedStdOut;
			ExpectedStdOut.f_Insert((uint8 const *)c_StdOut, sizeof(c_StdOut) - 1);
			NMib::NContainer::CIOByteVector ExpectedStdErr;
			ExpectedStdErr.f_Insert((uint8 const *)c_StdErr, sizeof(c_StdErr) - 1);

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				NMib::NSys::fg_ConsoleOutputBinary(ExpectedStdOut);
				NMib::NSys::fg_ConsoleErrorOutputBinary(ExpectedStdErr);
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
				return;
			}

			TCAtomic<EExitResult> Exited = EExitResult_None;
			TCAtomic<uint32> ExitCode = 66;
			NMib::NContainer::CIOByteVector StdOut;
			NMib::NContainer::CIOByteVector StdErr;
			NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
			Params.m_Parameters = fs_GetTestPath(fg_TestGetCurrentPath(), "", "Null");

			Params.m_bThreaded = true;
			NMib::NThread::CMutual Lock;
			Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					DMibLock(Lock);
					switch (_State.f_GetTypeID())
					{
					case NMib::NProcess::EProcessLaunchState_Launched: break;
					case NMib::NProcess::EProcessLaunchState_Exited:
						{
							ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
							Exited = EExitResult_Exited;
						}
						break;
					case NMib::NProcess::EProcessLaunchState_LaunchFailed:
						{
							Exited = EExitResult_NotLaunched;
							DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
						}
						break;
					}
				}
			;

			Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					DMibLock(Lock);
					if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
						StdOut.f_Insert((uint8 const *)_Output.f_GetStr(), _Output.f_GetLen());
					else if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdErr)
						StdErr.f_Insert((uint8 const *)_Output.f_GetStr(), _Output.f_GetLen());
				}
			;

			{
				auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
			}

			DMibLock(Lock);
			DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
			DMibExpect(StdOut, ==, ExpectedStdOut);
			DMibExpect(StdErr, ==, ExpectedStdErr);
			DMibExpect(ExitCode.f_Load(), ==, m_ExitCode.f_Get());
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestOutputBeforeStdIn()
	{
		DMibTestSuite("Output Before StdIn")
		{
			// The child writes its output before reading stdin. If the write to the child's stdin blocks the proxy's dispatch thread,
			// the launch thread must still forward the output.
			constexpr umint c_nChunkBytes = 64 * 1024;
			constexpr umint c_nOutputBytes = 512 * c_nChunkBytes;
			constexpr umint c_nInputBytes = 16 * c_nChunkBytes;

			NMib::NStr::CStr Chunk;
			for (umint iByte = 0; iByte < c_nChunkBytes; ++iByte)
				Chunk += "x";

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				for (umint nWritten = 0; nWritten < c_nOutputBytes; nWritten += c_nChunkBytes)
					DMibConOutRaw(Chunk);

				NMib::NThread::CMutual Lock;
				umint nInput = 0;
				NMib::NThread::CEvent InputEvent;

				NMib::NProcess::CStdInReaderParams Params = NMib::NProcess::CStdInReaderParams::fs_Create
					(
						[&](NMib::NProcess::EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
						{
							DMibLock(Lock);
							nInput += _Input.f_GetLen();
							if (nInput >= c_nInputBytes)
								InputEvent.f_SetSignaled();
						}
					)
				;

				NMib::NProcess::CStdInReader Reader(NMib::fg_Move(Params));

				if (InputEvent.f_WaitTimeout(60.0))
					NMib::NTest::fg_TestSetReturnValue(99);
				else
					NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());

				return;
			}

			// Callbacks can outlive the test if a check fails. Keep their state alive until the last callback releases it.
			struct CState
			{
				NMib::NThread::CMutual m_Lock;
				NMib::NThread::CEvent m_ExitedEvent;
				typename TCGetProxiedType<tf_ProxyType>::CType *m_pLauncher = nullptr;
				NMib::NStr::CStr m_Input;
				umint m_nOutput = 0;
				uint32 m_ExitCode = 66;
			};

			NMib::NStorage::TCSharedPointer<CState> pState = NMib::fg_Construct();
			for (umint nInput = 0; nInput < c_nInputBytes; nInput += c_nChunkBytes)
				pState->m_Input += Chunk;

			NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
			Params.m_Parameters = fs_GetTestPath(fg_TestGetCurrentPath(), "", "Null");
			Params.m_bThreaded = true;
			Params.m_fOnStateChange = [pState](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					DMibLock(pState->m_Lock);
					switch (_State.f_GetTypeID())
					{
					case NMib::NProcess::EProcessLaunchState_Launched:
						{
							if (pState->m_pLauncher)
								pState->m_pLauncher->f_SendStdIn(pState->m_Input);
						}
						break;
					case NMib::NProcess::EProcessLaunchState_Exited:
						{
							pState->m_ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
							pState->m_ExitedEvent.f_SetSignaled();
						}
						break;
					case NMib::NProcess::EProcessLaunchState_LaunchFailed:
						{
							DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							pState->m_ExitedEvent.f_SetSignaled();
						}
						break;
					}
				}
			;

			Params.m_fOnOutput = [pState](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					DMibLock(pState->m_Lock);
					if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
						pState->m_nOutput += _Output.f_GetLen();
				}
			;

			{
				NMib::NStorage::TCUniquePointer<typename TCGetProxiedType<tf_ProxyType>::CType> pLaunch;
				{
					DMibLock(pState->m_Lock);
					pLaunch = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcessTree);
					pState->m_pLauncher = pLaunch.f_Get();
				}

				bool bTimedOut = pState->m_ExitedEvent.f_WaitTimeout(60.0);

				DMibLock(pState->m_Lock);
				pState->m_pLauncher = nullptr;
				DMibExpectFalse(bTimedOut);
			}

			DMibLock(pState->m_Lock);
			DMibExpect(pState->m_nOutput, ==, c_nOutputBytes);
			DMibExpect(pState->m_ExitCode, ==, m_ExitCode.f_Get());
		};
	}

	void CProcessLaunch_Tests::f_TestInterruptedStdInWrite()
	{
		DMibTestSuite("Interrupted StdIn Write")
		{
			using namespace NMib::NStr;

			constexpr umint c_nInputBytes = 1024 * 1024;
			constexpr fp64 c_Timeout = 60.0;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
#ifndef DPlatformFamily_Windows
				// Leave stdin unread until the parent confirms that the signal handler ran.
				CStr SyncDirectory = NMib::fg_GetSys()->f_GetEnvironmentVariable("MibTestInterruptedStdInDirectory");

				if (!fg_WaitForInput(0, c_Timeout))
				{
					NMib::NTest::fg_TestSetReturnValue(98);
					return;
				}

				int ReadyFifo = open((SyncDirectory / "Ready").f_GetStr(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
				bool bReady = ReadyFifo != -1 && write(ReadyFifo, "\n", 1) == 1;
				if (ReadyFifo != -1)
					close(ReadyFifo);

				int ContinueFifo = open((SyncDirectory / "Continue").f_GetStr(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
				bool bContinue = bReady && ContinueFifo != -1 && fg_WaitForInput(ContinueFifo, c_Timeout);
				if (ContinueFifo != -1)
					close(ContinueFifo);

				if (!bContinue)
				{
					NMib::NTest::fg_TestSetReturnValue(97);
					return;
				}
#endif

				NMib::NThread::CMutual Lock;
				umint nInput = 0;
				NMib::NThread::CEvent EndOfFileEvent;

				NMib::NProcess::CStdInReaderParams Params = NMib::NProcess::CStdInReaderParams::fs_CreateBinary
					(
						[&](NMib::NProcess::EStdInReaderOutputType _Type, NMib::NContainer::CIOByteVector const &_Input, NMib::NStr::CStr const &_Error)
						{
							DMibLock(Lock);
							if (_Type == NMib::NProcess::EStdInReaderOutputType_StdIn)
								nInput += _Input.f_GetLen();
							else if (_Type == NMib::NProcess::EStdInReaderOutputType_EndOfFile)
								EndOfFileEvent.f_SetSignaled();
							else
								DMibConErrOut("StdIn error: {}\n", _Error);
						}
					)
				;

				NMib::NProcess::CStdInReader Reader(NMib::fg_Move(Params));

				if (EndOfFileEvent.f_WaitTimeout(c_Timeout))
				{
					NMib::NTest::fg_TestSetReturnValue(99);
					return;
				}

				DMibLock(Lock);
				DMibConOut("{}", nInput);
				NMib::NTest::fg_TestSetReturnValue(m_ExitCode.f_Get());
				return;
			}

			struct CState
			{
				NMib::NThread::CMutual m_Lock;
				NMib::NThread::CEvent m_LaunchedEvent;
				NMib::NThread::CEvent m_ExitedEvent;
				NMib::NStr::CStr m_StdOut;
				NMib::NStr::CStr m_Errors;
				uint32 m_ExitCode = 66;
			};

			NMib::NStorage::TCSharedPointer<CState> pState = NMib::fg_Construct();

			NMib::NStr::CStr Input;
			for (umint iByte = 0; iByte < c_nInputBytes; ++iByte)
				Input += "x";

			NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath(), "");
			Params.m_Parameters = fs_GetTestPath(fg_TestGetCurrentPath(), "", "Null");
			Params.m_bThreaded = true;
			Params.m_fOnStateChange = [pState](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					DMibLock(pState->m_Lock);
					switch (_State.f_GetTypeID())
					{
					case NMib::NProcess::EProcessLaunchState_Launched:
						{
							pState->m_LaunchedEvent.f_SetSignaled();
						}
						break;
					case NMib::NProcess::EProcessLaunchState_Exited:
						{
							pState->m_ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
							pState->m_ExitedEvent.f_SetSignaled();
						}
						break;
					case NMib::NProcess::EProcessLaunchState_LaunchFailed:
						{
							pState->m_Errors += _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>();
							pState->m_LaunchedEvent.f_SetSignaled();
							pState->m_ExitedEvent.f_SetSignaled();
						}
						break;
					}
				}
			;

			Params.m_fOnOutput = [pState](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					DMibLock(pState->m_Lock);
					if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
						pState->m_StdOut += _Output;
					else
						pState->m_Errors += _Output;
				}
			;

#ifndef DPlatformFamily_Windows
			CStr SyncDirectory = NMib::NFile::CFile::fs_GetProgramDirectory() / ("TestProcess_{}"_f << NMib::NFile::CFile::fs_MakeNiceFilename(fg_TestGetCurrentPath()));
			if (NMib::NFile::CFile::fs_FileExists(SyncDirectory, NMib::NFile::EFileAttrib_Directory))
				NMib::NFile::CFile::fs_DeleteDirectoryRecursive(SyncDirectory, true);
			NMib::NFile::CFile::fs_CreateDirectory(SyncDirectory);
			fg_TestAddCleanupPath(SyncDirectory);
			Params.m_Environment["MibTestInterruptedStdInDirectory"] = SyncDirectory;

			// Keep both ends open so the child can connect without waiting and a signal sent before the child opens its end stays buffered.
			int ReadyFifo = -1;
			int ContinueFifo = -1;
			auto CloseFifos = NMib::g_OnScopeExit / [&]
				{
					if (ReadyFifo != -1)
						close(ReadyFifo);
					if (ContinueFifo != -1)
						close(ContinueFifo);
				}
			;
			auto fCreateFifo = [&](CStr const &_Name) -> int
				{
					CStr Path = SyncDirectory / _Name;
					if (mkfifo(Path.f_GetStr(), 0600) != 0)
						return -1;

					return open(Path.f_GetStr(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
				}
			;
			ReadyFifo = fCreateFifo("Ready");
			ContinueFifo = fCreateFifo("Continue");
			DMibAssert(ReadyFifo, !=, -1);
			DMibAssert(ContinueFifo, !=, -1);

			DMibAssert(pipe(g_StdInWriteInterruptedPipe), ==, 0);
			auto CloseInterruptedPipe = NMib::g_OnScopeExit / [&]
				{
					close(NMib::fg_Exchange(g_StdInWriteInterruptedPipe[0], -1));
					close(NMib::fg_Exchange(g_StdInWriteInterruptedPipe[1], -1));
				}
			;

			g_bStdInWriteInterrupted.f_Store(false);
			struct sigaction Interrupt = {};
			Interrupt.sa_handler = &fg_OnStdInWriteInterrupt;
			sigemptyset(&Interrupt.sa_mask);
			struct sigaction PreviousInterrupt = {};
			DMibAssert(sigaction(SIGUSR2, &Interrupt, &PreviousInterrupt), ==, 0);
			auto RestoreInterrupt = NMib::g_OnScopeExit / [&]
				{
					DMibExpect(sigaction(SIGUSR2, &PreviousInterrupt, nullptr), ==, 0);
				}
			;

			NMib::NThread::CEvent SenderStartedEvent;
			pthread_t SenderThread = {};
#endif

			{
				auto pLaunch = f_CreateLaunch<false>(Params, NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcessTree);

				DMibExpectFalse(pState->m_LaunchedEvent.f_WaitTimeout(c_Timeout));

				auto pSender = NMib::NThread::CThreadObject::fs_StartThread
					(
						[&](NMib::NThread::CThreadObject *_pThread) -> aint
						{
#ifndef DPlatformFamily_Windows
							SenderThread = pthread_self();
							SenderStartedEvent.f_SetSignaled();
#endif
							pLaunch->f_SendStdIn(Input);
							pLaunch->f_CloseStdIn();
							return 0;
						}
						, "StdIn sender"
					)
				;

#ifndef DPlatformFamily_Windows
				// Wait for the child to confirm that input reached the pipe before signaling the sender.
				DMibExpectTrue(fg_WaitForInput(ReadyFifo, c_Timeout));

				DMibExpectFalse(SenderStartedEvent.f_WaitTimeout(c_Timeout));
				DMibExpect(pthread_kill(SenderThread, SIGUSR2), ==, 0);

				DMibExpectTrue(fg_WaitForInput(g_StdInWriteInterruptedPipe[0], c_Timeout));
				DMibExpectTrue(g_bStdInWriteInterrupted.f_Load());
				DMibExpect(write(ContinueFifo, "\n", 1), ==, 1);
#endif

				pSender->f_Stop(true);

				DMibExpectFalse(pState->m_ExitedEvent.f_WaitTimeout(c_Timeout));
			}

			CStr ExpectedStdOut = "{}"_f << c_nInputBytes;

			DMibLock(pState->m_Lock);
			DMibExpect(pState->m_Errors, ==, "");
			DMibExpect(pState->m_StdOut, ==, ExpectedStdOut);
			DMibExpect(pState->m_ExitCode, ==, m_ExitCode.f_Get());
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestCloseDuringStartup()
	{
		DMibTestSuite("Close During Startup")
		{
			using namespace NMib::NStr;

			// The child waits twice as long as the test allows for a stop or close. A lost request would let the child run past the deadline.
			constexpr fp64 c_ProcessTime = 60.0;

			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
				NMib::NThread::CEvent StopEvent;
#ifdef DPlatformFamily_Windows
				// A stop that comes before this reaches the handler as well, so the process always ends by itself.
				auto Handler = NMib::NProcess::NPlatform::fg_Process_WaitForTermination
					(
						[&]
						{
							StopEvent.f_SetSignaled();
						}
					)
				;
#endif
				StopEvent.f_WaitTimeout(c_ProcessTime);
				return;
			}

			// Callbacks can outlive the test if a check fails. Keep their state alive until the last callback releases it.
			struct CState
			{
				NMib::NThread::CMutual m_Lock;
				NMib::NThread::CEvent m_ExitedEvent;
				bool m_bExited = false;
				uint32 m_ExitCode = 0;
				NMib::NStr::CStr m_LaunchError;
				NMib::NStr::CStr m_StopErrors;
			};

			NMib::NStr::CStr TestPath = fg_TestGetCurrentPath();

			for (umint iCase = 0; iCase < 2; ++iCase)
			{
				bool bStop = iCase == 1;
				DMibTestPath(bStop ? "Stop and close" : "Close");

				// Repeat the launch to exercise different timings between the request and process startup.
				constexpr umint c_nLaunches = 10;
				umint nDroppedStops = 0;
				for (umint iLaunch = 0; iLaunch < c_nLaunches; ++iLaunch)
				{
					DMibTestPath("{}"_f << iLaunch);

					NMib::NStorage::TCSharedPointer<CState> pState = NMib::fg_Construct();

					NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(TestPath, "");
					Params.m_Parameters = fs_GetTestPath(TestPath, "", "Null");
					Params.m_bThreaded = true;
					Params.m_bCreateNewProcessGroup = bStop; // Windows needs a separate process group for this stop request.
					Params.m_fOnStateChange = [pState](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
						{
							DMibLock(pState->m_Lock);
							if (_State.f_GetTypeID() == NMib::NProcess::EProcessLaunchState_Exited)
							{
								pState->m_bExited = true;
								pState->m_ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								pState->m_ExitedEvent.f_SetSignaled();
							}
							else if (_State.f_GetTypeID() == NMib::NProcess::EProcessLaunchState_LaunchFailed)
							{
								pState->m_LaunchError = _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>();
								pState->m_ExitedEvent.f_SetSignaled();
							}
						}
					;
					Params.m_fOnOutput = [pState](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
						{
							// The proxy prefixes request failures with "error: ". Errors from a stop queued during startup lack that prefix.
							DMibLock(pState->m_Lock);
							if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_GeneralError && _Output.f_StartsWith("error: "))
								pState->m_StopErrors += _Output;
						}
					;

					NMib::NTime::CStopwatch Stopwatch(true);
					{
						auto pLaunch = f_CreateLaunch<true>(Params, NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcessTree);
						if (bStop)
						{
							NMib::NSys::fg_Thread_Sleep(fp32(iLaunch) * 0.002f); // Also reach later parts of the startup.
							pLaunch->m_pLaunch->f_StopProcess();

							// Wait for the stop to take effect before closing. Otherwise the close could hide a lost stop request.
#ifdef DPlatformFamily_Windows
							// Windows sometimes drops the control event for a process that is still starting, but accepts the call that sends it.
							if (pState->m_ExitedEvent.f_WaitTimeout(c_ProcessTime / 12))
							{
								++nDroppedStops;
								pLaunch->m_pLaunch->f_StopProcess();
							}
							DMibExpectFalse(pState->m_ExitedEvent.f_WaitTimeout(c_ProcessTime / 4));
#else
							DMibExpectFalse(pState->m_ExitedEvent.f_WaitTimeout(c_ProcessTime / 2));
#endif
						}
						pLaunch->f_Close(NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcess | NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					}
					fp64 CloseTime = Stopwatch.f_GetTime();

					{
						DMibLock(pState->m_Lock);
						DMibExpect(pState->m_LaunchError, ==, "");
						DMibExpect(pState->m_StopErrors, ==, "");
						DMibExpectTrue(pState->m_bExited);
#ifdef DPlatformFamily_Windows
						// Windows refuses to start a process that gets a control event while Windows loads it. None of the process's own code runs then.
						constexpr uint32 c_StatusDllInitFailed = 0xC0000142;
						// Core ends a process that has not set its handler five seconds after its start. Its clock has a coarser resolution than the stopwatch.
						constexpr uint32 c_StatusControlCExit = 0xC000013A;
						bool bEndedWithoutHandler = pState->m_ExitCode == c_StatusControlCExit && CloseTime > 4.9;
						if (bStop && pState->m_ExitCode != c_StatusDllInitFailed && !bEndedWithoutHandler)
							DMibExpect(pState->m_ExitCode, ==, 0u);
#endif
					}

					DMibExpect(CloseTime, <, c_ProcessTime / 2);
					if (CloseTime >= c_ProcessTime / 2)
						break;
				}

				DMibExpect(nDroppedStops, <, c_nLaunches / 2);
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestWebLaunch()
	{
		DMibTestSuite("WebLaunch")
		{
			NMib::NAtomic::TCAtomic<int32> Finished;
			NMib::NThread::CEventAutoReset Event;
			NMib::NProcess::CProcessLaunchParams Params = NMib::NProcess::CProcessLaunchParams::fs_LaunchURL
				(
					""
					, "http://localhost"
					, [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								++Finished;
								Event.f_Signal();
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								DMibTrace("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
								++Finished;
								Event.f_Signal();
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				)
			;

			NMib::NContainer::TCVector<NMib::NStorage::TCUniquePointer<typename TCGetProxiedType<tf_ProxyType>::CType>> Launches;
			umint nCores = NMib::NSys::fg_Thread_GetVirtualCores();
			for (umint iLaunch = 0; iLaunch < nCores * 2; ++iLaunch)
				Launches.f_Insert(f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone));

			Launches.f_Clear();
			while (Finished.f_Load() != nCores * 2)
				Event.f_Wait();
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestSimpleURLLaunch()
	{
		DMibTestSuite(NMib::NTest::CTestCategory("SimpleURL") << NMib::NTest::CTestGroup("Manual"))
		{
			NMib::NThread::CMutual Lock;
			TCAtomic<EExitResult> Exited = EExitResult_None;
			TCAtomic<bool> bFailed = false;
			TCAtomic<uint32> ExitCode = 33;
			NMib::NStr::CStr FailedMessage;

			NMib::NProcess::CProcessLaunchParams Params = NMib::NProcess::CProcessLaunchParams::fs_LaunchURL
				(
					""
					, "http://localhost"
					, [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								bFailed = true;
								Exited = EExitResult_NotLaunched;
								{
									DMibLock(Lock);
									FailedMessage = _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>();
								}
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				)
			;

			{
				DMibTestPath("Success");

				Params.m_Target = "http://www.malterlib.com";
				Exited = EExitResult_None;
				ExitCode = 66;

				{
					auto Launch = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
				}

#ifdef DPlatformFamily_Linux
				if (tf_ProxyType == EProxyType_ElevatedProxied)
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr("Launching a document or URL elevated is not supported on Linux."));
				}
				else
#endif
				{
					DMibLock(Lock);
					DMibTest(!DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(0));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr(""));
				}
			}

			{
				DMibTestPath("Failed");

				Params.m_Target = "failed://www.malterlib.com";
				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					FailedMessage.f_Clear();
				}

				{
					auto Launch = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
				}

#ifdef DPlatformFamily_Linux
				if (tf_ProxyType == EProxyType_ElevatedProxied)
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr("Launching a document or URL elevated is not supported on Linux."));
				}
				else
#endif
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(FailedMessage) != DMibExpr(""));
				}
			}

			{
				DMibTestPath("Linger");

				Params.m_Target = "http://www.malterlib.com";
				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					FailedMessage.f_Clear();
				}

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
				}

				while (Exited.f_Load() == EExitResult_None)
					NMib::NSys::fg_Thread_SmallestSleep();

#ifdef DPlatformFamily_Linux
				if (tf_ProxyType == EProxyType_ElevatedProxied)
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr("Launching a document or URL elevated is not supported on Linux."));
					DMibExpect(FailedMessage.f_Trim(), ==, "Launching a document or URL elevated is not supported on Linux.");
				}
				else
#endif
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(0));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr(""));
				}
			}

			{
				DMibTestPath("Dispatcher");

				NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

				Params.m_Target = "http://www.malterlib.com";
				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					FailedMessage.f_Clear();
				}
				Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
					{
						DispatchQueue.f_Push(_fToDispatch);
					}
				;

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
				}
				while (Exited.f_Load() == EExitResult_None)
				{
					NMib::NSys::fg_Thread_SmallestSleep();
					while (auto QueueEntry = DispatchQueue.f_Pop())
						(*QueueEntry)();
				}

#ifdef DPlatformFamily_Linux
				if (tf_ProxyType == EProxyType_ElevatedProxied)
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(bFailed.f_Load()));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr("Launching a document or URL elevated is not supported on Linux."));
				}
				else
#endif
				{
					DMibLock(Lock);
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(0));
					DMibTest(DMibExpr(FailedMessage) == DMibExpr(""));
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestProxyFailure(bool _bThreaded, bool _bForceFork)
	{
		DMibTestSuite((_bThreaded ? "Proxy failure" : "Proxy failure non threaded"))
		{
			if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
			{
			}
			else
			{
				NMib::NThread::CMutual Lock;
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NStr::CStr StdOut;
				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams();
				Params.m_bThreaded = _bThreaded;
				Params.m_bForceFork = _bForceFork;
				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				;

				Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
							StdOut += _Output;
						else
							DMibConErrOut("Unexpected output: {}\r\n", _Output);
					}
				;
				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				{
					DMibTestPath("Block on exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_NotLaunched));
				}

				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					StdOut.f_Clear();
				}

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				while (Exited.f_Load() == EExitResult_None)
					NMib::NSys::fg_Thread_SmallestSleep();
				{
					DMibTestPath("Wait for exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_NotLaunched));
				}

				Exited = EExitResult_None;
				ExitCode = 66;
				{
					DMibLock(Lock);
					StdOut.f_Clear();
				}

				NMib::NContainer::TCThreadSafeQueue<NMib::NFunction::TCFunction<void ()>> DispatchQueue;

				Params.m_fDispatcher = [&](NMib::NFunction::TCFunction<void ()> const &_fToDispatch)
					{
						DispatchQueue.f_Push(_fToDispatch);
					}
				;

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>(Params, NMib::NProcess::EProcessLaunchCloseFlag_LingerUntilDone);
					if (!_bThreaded)
						pLauncher->f_Start();
				}

				while (Exited.f_Load() == EExitResult_None)
				{
					NMib::NSys::fg_Thread_SmallestSleep();
					while (auto QueueEntry = DispatchQueue.f_Pop())
						(*QueueEntry)();
				}
				{
					DMibTestPath("Wait for exit with dispatch");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_NotLaunched));
				}
			}
		};
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_TestKillSandbox()
	{
		if (fg_TestReportFlags() & ETestReportFlag_ProcessRecursive)
		{
			DMibTestCategory("KillSandbox")
			{
				for (umint iSuite = 0; iSuite < 10; ++iSuite)
				{
					NMib::NStr::CStr Suite = NMib::NStr::CStr::fs_ToStr(iSuite);
					DMibTestSuite(Suite)
					{
						NMib::NStr::CStr FileToOpen = NMib::fg_GetSys()->f_GetEnvironmentVariable("LockFileDir");
						NMib::NFile::CFile::fs_CreateDirectory(FileToOpen);
						auto FileDir = FileToOpen;
						FileToOpen += NMib::NStr::CStr::CFormat("/{}.FileOpen") << iSuite;

						NMib::NFile::CFile File;
						File.f_Open(FileToOpen, NMib::NFile::EFileOpen_Write);
						File.f_SetAttributes
							(
								File.f_GetAttributes()
								| NMib::NFile::CFile::fs_GetValidAttributes()
								| NMib::NFile::EFileAttrib_EveryoneWrite
								| NMib::NFile::EFileAttrib_GroupWrite
								| NMib::NFile::EFileAttrib_UserWrite
							)
						;

#ifndef DPlatformFamily_Windows
						NMib::NStr::CStr User = NMib::fg_GetSys()->f_GetEnvironmentVariable("MalterlibOriginalUser");
						NMib::NStr::CStr Group = NMib::fg_GetSys()->f_GetEnvironmentVariable("MalterlibOriginalGroup");

						NMib::NFile::CFile::fs_SetOwner(FileToOpen, User);
						NMib::NFile::CFile::fs_SetGroup(FileToOpen, Group);
						NMib::NFile::CFile::fs_SetOwner(FileDir, User);
						NMib::NFile::CFile::fs_SetGroup(FileDir, Group);
#endif

						if (iSuite == 0)
						{
							while (true)
								NMib::NSys::fg_Thread_Sleep(1.0);
						}
						NMib::NStr::CStr NextPath = fs_GetTestPath(NMib::NFile::CFile::fs_GetPath(fg_TestGetCurrentPath()), NMib::NStr::CStr::fs_ToStr(iSuite - 1), "Null");
						NMib::NStr::CStr StdOut;
						NMib::NStr::CStr StdErr;
						uint32 ExitCode;
						NMib::NProcess::CProcessLaunch::fs_LaunchBlock(NMib::NFile::CFile::fs_GetProgramPath(), NextPath, StdOut, StdErr, ExitCode);

						if (!StdErr.f_IsEmpty())
							DMibConErrOutRaw(StdErr);
					};
				}
			};
		}
		else
		{
			DMibTestCategoryFlags("KillSandbox", ETestCategoryFlag_DisableExceptionFilter | ETestCategoryFlag_Tests)
			{
				NMib::NThread::CMutual Lock;
				TCAtomic<EExitResult> Exited = EExitResult_None;
				TCAtomic<uint32> ExitCode = 66;
				NMib::NStr::CStr StdOut;

				NMib::NProcess::CProcessLaunchParams Params = f_GetLaunchParams(fg_TestGetCurrentPath() + "/9", "", "Null");

				Params.m_bSandboxed = true;

				NMib::NStr::CStr TempDirectory = NMib::NFile::CFile::fs_GetTemporaryDirectory() + "/MalterlibProcessKill/" + NMib::NCryptography::fg_GetRandomUuidString();
				NMib::NFile::CFile::fs_CreateDirectory(TempDirectory);
				Params.m_Environment["LockFileDir"] = TempDirectory;
				Params.m_Environment["MalterlibOriginalUser"] = NMib::NSys::fg_UserManagement_GetProcessRealUserName();
				Params.m_Environment["MalterlibOriginalGroup"] = NMib::NSys::fg_UserManagement_GetProcessRealGroupName();

				Params.m_fOnStateChange = [&](NMib::NProcess::CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
					{
						DMibLock(Lock);
						switch (_State.f_GetTypeID())
						{
						case NMib::NProcess::EProcessLaunchState_Exited:
							{
								ExitCode = _State.f_Get<NMib::NProcess::EProcessLaunchState_Exited>();
								Exited = EExitResult_Exited;
							}
							break;
						case NMib::NProcess::EProcessLaunchState_LaunchFailed:
							{
								Exited = EExitResult_NotLaunched;
								DMibConErrOut("Error: {}\r\n", _State.f_Get<NMib::NProcess::EProcessLaunchState_LaunchFailed>());
							}
							break;
						case NMib::NProcess::EProcessLaunchState_Launched: break;
						}
					}
				;

				NMib::NStr::CStr StdErr;

				Params.m_fOnOutput = [&](NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
					{
						DMibLock(Lock);
						if (_OutputType == NMib::NProcess::EProcessLaunchOutputType_StdOut)
							StdOut += _Output;
						else
							StdErr += _Output;
					}
				;

				{
					auto pLauncher = f_CreateLaunch<tf_ProxyType != EProxyType_None>
						(
							Params
							, NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit | NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcess
						)
					;

					// Wait until all child processes are launched
					NMib::NTime::CStopwatch Stopwatch;
					Stopwatch.f_Start();
					bool bTimedOutCreated = true;
					while (bTimedOutCreated && Stopwatch.f_GetTime() < 100.0)
					{
						bTimedOutCreated = false;
						for (int iFile = 0; iFile < 10; ++iFile)
						{
							NMib::NStr::CStr FileToOpen = TempDirectory + NMib::NStr::CStr(NMib::NStr::CStr::CFormat("/{}.FileOpen") << iFile);

							if (!NMib::NFile::CFile::fs_FileExists(FileToOpen))
							{
								bTimedOutCreated = true;
								break;
							}
						}
					}

					DMibTest(!DMibExpr(bTimedOutCreated));
				}

				// Terminate, and wait for child processes to terminate

				// Wait until all child processes are launched
				{
					NMib::NTime::CStopwatch Stopwatch;
					Stopwatch.f_Start();
					bool bTimedOutTerminate = true;
					while (bTimedOutTerminate && Stopwatch.f_GetTime() < 100.0)
					{
						bTimedOutTerminate = false;
						for (int iFile = 0; iFile < 10; ++iFile)
						{
							NMib::NStr::CStr FileToOpen = TempDirectory + NMib::NStr::CStr(NMib::NStr::CStr::CFormat("/{}.FileOpen") << iFile);

							if (NMib::NFile::CFile::fs_FileExists(FileToOpen))
							{
								try
								{
									{
										NMib::NFile::CFile File;
										File.f_Open(FileToOpen, NMib::NFile::EFileOpen_Write);
									}
									NMib::NFile::CFile::fs_DeleteFile(FileToOpen);
								}
								catch (NMib::NFile::CExceptionFile const &)
								{
									bTimedOutTerminate = true;
									break;
								}
							}
						}
					}
					try
					{
						NMib::NFile::CFile::fs_DeleteDirectory(TempDirectory);
					}
					catch (NMib::NFile::CExceptionFile const &)
					{
					}

					DMibTest(!DMibExpr(bTimedOutTerminate));
				}

				{
					DMibLock(Lock);
					DMibTestPath("Block on exit");
					DMibTest(DMibExpr(Exited.f_Load()) == DMibExpr(EExitResult_Exited));
					DMibTest(DMibExpr(ExitCode.f_Load()) == DMibExpr(255));
#if defined(DPlatformFamily_macOS)
					DMibTest(DMibExpr(StdErr.f_Trim()) == DMibExpr("Process terminated due to signal 9") || DMibExpr(StdErr.f_Trim()) == DMibExpr("Process terminated due to signal 19"));
#elif !defined(DPlatformFamily_Windows)
					DMibTest(DMibExpr(StdErr.f_Trim()) == DMibExpr("Process terminated due to signal 9"));
#endif
				}
			};
		}
	}

	template <EProxyType tf_ProxyType>
	void CProcessLaunch_Tests::f_DoAllTests(bool _bForceFork)
	{
		f_EnableClientFailure(false);

		NMib::NStr::CStr Desc = "Normal";
		if (tf_ProxyType == EProxyType_Proxied)
			Desc = "Proxied";
		else if (tf_ProxyType == EProxyType_ElevatedProxied)
			Desc = "Proxied Elevated";

		if (_bForceFork)
			Desc += " Fork";

		NMib::NTest::CTestCategory TestCategory(Desc);

		if (tf_ProxyType == EProxyType_ElevatedProxied)
			TestCategory << NMib::NTest::CTestGroup("Manual");

		DMibTestCategory(TestCategory)
		{
			f_TestExecutable<tf_ProxyType>(true, _bForceFork);
			f_TestExecutable<tf_ProxyType>(false, _bForceFork);
#ifdef DPlatformFamily_Windows
			f_TestDocument<tf_ProxyType>();
#endif
			f_TestElevation<tf_ProxyType>();
			if (tf_ProxyType == EProxyType_None)
				f_TestElevationStdIn();

			f_TestDeElevation<tf_ProxyType>();
			f_TestPerformance<tf_ProxyType>(true, _bForceFork);
			f_TestPerformance<tf_ProxyType>(false, _bForceFork);
#ifdef DPlatformFamily_Windows
			f_TestSandbox<tf_ProxyType>();
#endif
			f_TestKillSandbox<tf_ProxyType>();
			f_TestExecutableFromDll<tf_ProxyType>();
#ifndef DPlatformFamily_Linux // Not supported on linux for now
#	ifdef DPlatformFamily_macOS
			if (NMib::NProcess::NPlatform::fg_Process_GetElevation() >= NMib::NProcess::EProcessElevation_IsElevated) // Process pause is unreliable unless root is used for now
#	endif
				f_TestLimits<tf_ProxyType>();
#endif
			f_TestStdOut<tf_ProxyType>();
			f_TestBinaryOutput<tf_ProxyType>();
			f_TestTextOutputStartingWithNUL<tf_ProxyType>();
			if (tf_ProxyType != EProxyType_None)
			{
				f_TestOutputBeforeStdIn<tf_ProxyType>();
				f_TestCloseDuringStartup<tf_ProxyType>();
			}
			else
				f_TestInterruptedStdInWrite();
			f_TestSimpleURLLaunch<tf_ProxyType>();

			if (tf_ProxyType != EProxyType_None)
			{
				f_EnableClientFailure(true);
				f_TestProxyFailure<tf_ProxyType>(true, _bForceFork);
				f_TestProxyFailure<tf_ProxyType>(false, _bForceFork);
			}
			//f_TestWebLaunch();
		};
	}

	void CProcessLaunch_Tests::f_DoTests()
	{
		f_DoProxyServer();

		for (auto iTest = 0; iTest < 2; ++iTest)
		{
			NMib::NStr::CStr Path = "ExitCode0";
			if (iTest == 1)
			{
				Path = "ExitCode33";
				m_ExitCode = 33;
			}
			DMibTestCategory(Path)
			{
				m_bProxyElevation = false;
				f_DoAllTests<EProxyType_None>(false);
				f_DoAllTests<EProxyType_Proxied>(false);
				m_bProxyElevation = true;
				f_DoAllTests<EProxyType_ElevatedProxied>(false);

#ifndef DPlatformFamily_Windows
				m_bProxyElevation = false;
				f_DoAllTests<EProxyType_None>(true);
				f_DoAllTests<EProxyType_Proxied>(true);
				m_bProxyElevation = true;
				f_DoAllTests<EProxyType_ElevatedProxied>(true);
#endif
			};
		}
	}

	NMib::NStr::CStr CProcessLaunch_Tests::fp_GetLongOutput()
	{
		NMib::NStr::CStr Ret;

		NMib::NMisc::CRandomShiftRNG Random;
		for (auto iValue = 0; iValue < 1024 * 1024; ++iValue)
		{
			if (iValue % 1024 == 0 && iValue != 0)
				Ret += "\n";
			Ret += NMib::NStr::CStr::CFormat("{nfh,sj1,sf0}") << Random.f_GetValue<uint32>();
		}

		return Ret;
	}

	DMibTestRegister(CProcessLaunch_Tests, Malterlib::Process);
}

