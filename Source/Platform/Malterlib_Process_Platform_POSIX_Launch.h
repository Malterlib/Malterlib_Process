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

#include "../Malterlib_Process_ProcessLaunchUnhandledOutput.h"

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

		bool f_Open(CProcessLaunchParams const &_Params, NStorage::TCSharedPointer<NPrivate::CUnhandledOutput> &&_pUnhandledOutput);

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
		bool f_Signal(int _Signal, bool _bGroup, NStr::CStr &o_Errors);
		void f_ReadTerminatedTreeOutput();
#ifdef DPlatformFamily_macOS
		task_t f_MachTask();
#endif
		void f_Cancel();

		virtual NStr::CStr f_GetThreadName() override;
		virtual aint f_Main() override;

		CProcessStatistics f_MemoryStatistics() const;
		CProcessStatistics f_OverallMemoryStatistics() const;
		CProcessStatistics f_OverallExecutionStatistics() const;

		NStorage::CIntrusiveRefCount m_RefCount;

		DIfRefCountDebugging(NStorage::CRefCountDebugReference m_DebugSelfRef);
		DIfRefCountDebugging(NStorage::CRefCountDebugReference m_DebugSelfThreadRef);

	private:
		struct CPendingSignal
		{
			int m_Signal = 0;
			bool m_bGroup = false;
		};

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
		void fp_CancelStdInWrites();
		void fp_ReportStdInErrors(bool _bLast);
		void fp_RedirectOutput(bool _bWaitForEOF);
		bool fp_SignalLocked(int _Signal, bool _bGroup, NStr::CStr &o_Errors);
		NStr::CStr fp_SendPendingSignals(bool _bStarted);
		bool fp_IsOutputPaused();
		EProcessLaunchCloseFlag fp_CloseTermination(EProcessLaunchCloseFlag _Flags) const;
		bool fp_ShouldPauseOutput();
		auto fp_CountUnhandled(umint _nBytes) -> NStorage::TCSharedPointer<NPrivate::CUnhandledOutput::CBytes>;
		static umint fsp_PipeOutputBytes(int _FileDes);
		static bool fsp_PipeHasOutput(int _FileDes);
		static bool fsp_PipeHasEnded(int _FileDes);
		void fp_Wakeup();
		void fp_DrainWakeupPipe();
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
		bool mp_bSandboxed = false;                                                // f_Close needs a separate copy because the launch thread can modify adjacent bit fields.
		NStorage::TCSharedPointer<NPrivate::CUnhandledOutput> mp_pUnhandledOutput; // Callbacks may outlive the launch thread and share this counter.

		NAtomic::TCAtomic<pid_t> mp_ProcessID;
		NThread::CMutual mp_NeedTerminationLock;
		NMib::NProcess::EProcessLaunchCloseFlag mp_NeedTermination;
		bool mp_bNeedWait;
		bool mp_bClosed;
		bool mp_bCloseRequested = false;                        // An explicit close can request termination before execve.
		bool mp_bOutputWithoutPausing = false;
		bool mp_bTreeTerminated = false;                        // The launch thread still needs to measure the bytes left in the pipes.
		bool mp_bOutputEndsAtTermination = false;               // Stop after the final read even if descendants keep the pipes open.
		umint mp_nOutputBytesWithoutPausing = 0;                // A nonzero count bypasses the pause. The next read can exceed the remaining count.
		bool mp_bStdErrFirst = false;                           // Read stderr first after observing a new pause while draining stdout.
		bool mp_bOutputPaused = false;                          // Only the launch thread tracks pause transitions.
		bool mp_bStarted;
		NAtomic::TCAtomic<uint32> mp_bReaped;                   // Once the process is reaped its ID can be given to another process
		NThread::CMutual mp_ReapLock;                           // This lock prevents wait4 from freeing the process ID during a signal or a tree lookup.
		bool mp_bProcessIDPublished = false;                    // Queue signals under mp_ReapLock until startup finishes.
		bool mp_bLaunchedProcess = false;                       // Under mp_ReapLock, distinguish startup failure from success without a process ID.
		NContainer::TCVector<CPendingSignal> mp_PendingSignals; // mp_ReapLock protects this queue.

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

		int mp_StdInCancelPipeRead = -1; // The launch thread wakes blocked stdin writers through this pipe.
		int mp_StdInCancelPipeWrite = -1;
		NAtomic::TCAtomic<bool> mp_bStdInCancelled = false;

		NThread::CMutual mp_StdInErrorLock;
		NStr::CStr mp_StdInErrors;            // The launch thread delivers these errors alongside other output.
		NAtomic::TCAtomic<bool> mp_bStdInErrorsPending;
		bool mp_bStdInErrorsReported = false; // Once set, the launch thread accepts no more stdin errors.
	};
}
