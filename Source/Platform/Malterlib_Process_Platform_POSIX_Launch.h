// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#ifdef DPlatformFamily_macOS
#	include <libproc.h>
#	include <mach/mach_types.h>
#elif defined(DPlatformFamily_Linux)
#	include <sys/time.h>
#	include <sys/resource.h>
#endif

#include "Malterlib_Process_Platform_POSIX_LaunchLimiter.h"

#include <Mib/Process/ProcessLaunch>

namespace NMib::NProcess::NPlatform
{
	static_assert(sizeof(pid_t) <= sizeof(umint));
	struct CProcessLaunchLink
	{
		DMibListLinkDS_Link(CProcessLaunchLink, m_Link);
	};

	auto fg_FindExecutable
		(
			NStr::CStr const &_Path
			, bool _bAllowLocate
			, NMib::NFile::EFileAttrib _Type
			, NContainer::TCVector<NStr::CStr> const &_ExtraPaths = {}
			, NStr::CStr const &_LocalPaths = {}
		)
		-> NStr::CStr
	;

	struct CPOSIXLaunchContext : public NThread::CThread, public CProcessLaunchLink
	{
		CPOSIXLaunchContext();
		~CPOSIXLaunchContext();

		bool f_Open(CProcessLaunchParams const &_Params);

		bool f_RedirectStdInWrite(int &_Pipe, NMib::NStr::CStr &_Errors);

		bool f_Start(EProcessLaunchCloseFlag _Flags);
		void f_Close(EProcessLaunchCloseFlag _Flags);

		bool f_IsRunning();
		NStr::CStr f_SendText(NStr::CStrIO const &_Text);
		void f_CloseStdIn();
		NStr::CStr f_SendBinary(NContainer::CIOByteVector const &_Data);
		fp64 f_GetRunningTime();
		umint f_GetID();
		bool f_TerminateTree(NStr::CStr &o_Errors);
#ifdef DPlatformFamily_macOS
		task_t f_MachTask();
#endif
		void f_Cancel();

		virtual NStr::CStr f_GetThreadName() override;
		virtual aint f_Main() override;

		CProcessStatistics f_OverallMemoryStatistics() const;
		CProcessStatistics f_OverallExecutionStatistics() const;
		bool f_OverallStatsAvailable() const;

		NStorage::CIntrusiveRefCount m_RefCount;

		DIfRefCountDebugging(NStorage::CRefCountDebugReference m_DebugSelfRef);
		DIfRefCountDebugging(NStorage::CRefCountDebugReference m_DebugSelfThreadRef);

	private:
		using NThread::CThread::f_Start;

		void fp_OnLaunched(NMib::NStr::CStr const &_Error, void *_pProcess, bool _bSuccess);
		void fp_OnOutput(NMib::NProcess::EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output);
		void fp_OnOutputBinary(NMib::NProcess::EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector &&_Output);
		void fp_OnExit(uint32 _ExitCode);
		bool fp_DoStart(NStr::CStr &_Errors);
		bool fp_LaunchChild(int &_StdOutRead, int &_StdOutWrite, int &_StdInRead, int &_StdInWrite, int &_StdErrRead, int &_StdErrWrite, NStr::CStr &_Errors);

		void fp_Close();
		virtual bool f_DestroyThread() override;
		void fp_DestroyPipe(int &_Handle);
		NStr::CStr fp_SendStdIn(void const *_pData, umint _nBytes);
		void fp_ReportStdInErrors(bool _bLast);
		void fp_RedirectOutput(bool _bWaitForEOF);
		void fp_UpdateOverallStats
			(
				rusage const &_RUsage
#ifdef DPlatformFamily_macOS
				, proc_taskallinfo const *_pTaskInfo
#endif
			)
		;

		NThread::CMutual mp_ExitTimeLock;
		fp64 mp_ExitTime;
		NTime::CStopwatch mp_TimeSinceStart;

		NMib::NProcess::CProcessLaunchParams mp_LastLaunchOptions;
		NAtomic::TCAtomic<pid_t> mp_ProcessID;
		NThread::CMutual mp_NeedTerminationLock;
		NMib::NProcess::EProcessLaunchCloseFlag mp_NeedTermination;
		bool mp_bNeedWait;
		bool mp_bClosed;
		bool mp_bStarted;
		NAtomic::TCAtomic<uint32> mp_bOverallStatsAvailable;
		NAtomic::TCAtomic<uint32> mp_bReaped; // Once the process is reaped its ID can be given to another process

		CSharedLimiter mp_pCPULimiter;

		mutable NThread::CMutual mp_OverallStatsLock;

		NStorage::TCOptional<rusage> mp_Overall_RUsage;
#ifdef DPlatformFamily_macOS
		NStorage::TCOptional<proc_taskallinfo> mp_Overall_TaskInfo;
#endif
		NThread::CMutual mp_PipeLock;

		int mp_StdinWrite; // write end of child's stdin pipe
		int mp_StdoutRead; // read end of child's stdout pipe
		int mp_StderrRead; // read end of child's stderr pipe

		int mp_WakeupPipeRead;
		int mp_WakeupPipeWrite;

		NThread::CMutual mp_StdInErrorLock;
		NStr::CStr mp_StdInErrors;            // Reported as output by the launch thread
		NAtomic::TCAtomic<bool> mp_bStdInErrorsPending;
		bool mp_bStdInErrorsReported = false; // The launch thread has reported its last output
	};
}
