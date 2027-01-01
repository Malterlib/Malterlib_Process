// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Function/Function>
#include <Mib/Core/OnScopeExitShared>

namespace NMib::NProcess
{
	struct CProcessLaunchParams;

	namespace NPrivate
	{
		struct CUnhandledOutput;
	}

	enum EProcessLaunchCloseFlag
	{
		EProcessLaunchCloseFlag_None                   = 0
		, EProcessLaunchCloseFlag_TerminateProcess     = DMibBit(0)
		, EProcessLaunchCloseFlag_LingerUntilDone      = DMibBit(1)
		, EProcessLaunchCloseFlag_BlockOnExit          = DMibBit(2)
		, EProcessLaunchCloseFlag_StopProcess          = DMibBit(3)
		, EProcessLaunchCloseFlag_CloseInProgress      = DMibBit(4)
		, EProcessLaunchCloseFlag_TerminateProcessTree = DMibBit(5)
	};

	enum EProcessElevation
	{
		EProcessElevation_None = 0
		, EProcessElevation_IsNotElevated // Implies that you can elevate
		, EProcessElevation_IsElevated    // Implies that you can de-elavate
		, EProcessElevation_IsRoot
	};

	enum EProcessStatUnit
	{
		EProcessStatUnit_GeneralNumber // Use m_CustomUnit
		, EProcessStatUnit_Bytes
		, EProcessStatUnit_Cycles
		, EProcessStatUnit_Seconds
		, EProcessStatUnit_Fraction
	};

	struct CProcessStat
	{
		CProcessStat(EProcessStatUnit _Unit, fp64 _Value, fp64 _IdealScale = 1.0, NMib::NStr::CStr const &_CustomUnit = NMib::NStr::CStr());

		fp64 f_GetValueWithScaledUnit(NStr::CStr &o_Unit) const;

		template <typename tf_CStr>
		void f_Format(tf_CStr &o_Str) const;

		EProcessStatUnit m_Unit;
		NMib::NStr::CStr m_CustomUnit;
		fp64 m_Value;
		fp64 m_IdealScale;
	};

	struct CProcessStatistics
	{
		template <typename tf_CStr>
		void f_Format(tf_CStr &o_Str) const;

		NMib::NContainer::TCMap<NMib::NStr::CStr, CProcessStat> m_Statistics;
	};

	struct CVersionInfo
	{
		uint64 f_GetFullVersion();

		uint16 m_Major;
		uint16 m_Minor;
		uint16 m_Revision;
		uint16 m_MinorRevision;
		NStr::CStr m_Branch;

		NStr::CStr m_GitBranch;
		NStr::CStr m_GitCommit;

		NTime::CTime m_BuildTime;
	};

	struct CStdInReaderParams;

	enum EProcessInfoFlag
	{
		EProcessInfoFlag_None              = 0
		, EProcessInfoFlag_ParentProcessID = DMibBit(0)
		, EProcessInfoFlag_StartTime       = DMibBit(1)
		, EProcessInfoFlag_FileName        = DMibBit(2)
		, EProcessInfoFlag_FullPath        = DMibBit(3)
		, EProcessInfoFlag_Args            = DMibBit(4)
		, EProcessInfoFlag_User            = DMibBit(5)
		, EProcessInfoFlag_ProcessGroupID  = DMibBit(6)
	};

	struct CProcessInfo
	{
		umint m_ProcessID;                             // Always returned
		umint m_ParentProcessID;                       // Returned for EProcessInfoFlag_ParentProcessID
		uint64 m_StartTime;                            // Returned for EProcessInfoFlag_StartTime
		NMib::NStr::CStr m_FileName;                   // Returned for EProcessInfoFlag_FileName
		NMib::NStr::CStr m_FullPath;                   // Returned for EProcessInfoFlag_FullPath
		NContainer::TCVector<NMib::NStr::CStr> m_Args; // Returned for EProcessInfoFlag_Args
		NMib::NStr::CStr m_RealUID;                    // Returned for EProcessInfoFlag_User
		NMib::NStr::CStr m_EffectiveUID;               // Returned for EProcessInfoFlag_User
		NMib::NStr::CStr m_RealGID;                    // Returned for EProcessInfoFlag_User
		NMib::NStr::CStr m_EffectiveGID;               // Returned for EProcessInfoFlag_User
		umint m_ProcessGroupID = 0;                    // Returned for EProcessInfoFlag_ProcessGroupID. Always 0 on Windows, which has no POSIX process groups.
	};

	namespace NPlatform
	{
		NMib::NStr::CStr fg_Process_GetComputerDomain();
		uint64 fg_Process_GetPhysicalMemory();

		void *fg_Process_Pause(umint _ProcessID);
		void fg_Process_Resume(umint _ProcessID, void *_pPauseToken);
		void fg_Process_Stop(umint _ProcessID);
		void fg_Process_Terminate(umint _ProcessID);

		umint fg_Process_GetCurrentUID();
		NMib::NStr::CStr fg_Process_GetBootIdentifier();
		umint fg_Process_GetCurrentGroupUID();
		bool fg_Process_GetProcessIsParentProcess(umint _ProcessID);
		bool fg_Process_IsRunning(umint _ProcessID);

		NMib::NStr::CStr fg_Process_GetUserName();
		NMib::NStr::CStr fg_Process_GetComputerName();
		NMib::NStr::CStr fg_Process_GetComputerAddress();
		NMib::NStr::CStr fg_Process_GetHostName();
		NMib::NStr::CStr fg_Process_GetFullyQualiedHostName();
		NMib::NStr::CStr fg_FindExecutable(NMib::NStr::CStr const &_Path, bool _bAllowLocate = true);

		EExecutionPriority fg_Process_GetPriority();
		void fg_Process_SetPriority(EExecutionPriority _Priority);

		auto fg_Process_Enum(NProcess::EProcessInfoFlag _ToGet = NProcess::EProcessInfoFlag_None, NContainer::TCVector<NProcess::CProcessInfo> *_pOldEnum = nullptr)
			-> NContainer::TCVector<NProcess::CProcessInfo>
		;

		void fg_Process_GetMemoryCurrentStatistics(void *_pProcess, NProcess::CProcessStatistics &_Stats);
		void fg_Process_GetMemoryOverallStatistics(void *_pProcess, NProcess::CProcessStatistics &_Stats);

		void fg_Process_GetExecutionCurrentStatistics(void *_pProcess, NProcess::CProcessStatistics &_Stats);
		void fg_Process_GetExecutionOverallStatistics(void *_pProcess, NProcess::CProcessStatistics &_Stats);

		void *fg_Process_StdInReader_Open(NMib::NProcess::CStdInReaderParams &&_Params);
		void fg_Process_StdInReader_Close(void *_pStdInReader);

		auto fg_Process_StdInReader_RegisterScreenChange(NFunction::TCFunction<void (NSys::CConsoleProperties const &_ConsoleProperties)> &&_fOnScreenChange) -> NMib::COnScopeExitShared;

		auto fg_ProcessLaunch_Open(NMib::NProcess::CProcessLaunchParams const &_Params, NStorage::TCSharedPointer<NMib::NProcess::NPrivate::CUnhandledOutput> &&_pUnhandledOutput) -> void *;
		void fg_ProcessLaunch_Start(void *_pLaunch, NMib::NProcess::EProcessLaunchCloseFlag _DestructFlags);
		void fg_ProcessLaunch_Close(void *_pLaunch, NMib::NProcess::EProcessLaunchCloseFlag _Flags);
		bool fg_ProcessLaunch_IsRunning(void *_pLaunch);
		NStr::CStr fg_ProcessLaunch_SendStdIn(void *_pLaunch, NMib::NStr::CStrIO const &_Data);
		void fg_ProcessLaunch_CloseStdIn(void *_pLaunch);
		NStr::CStr fg_ProcessLaunch_SendStdInBinary(void *_pLaunch, NContainer::CIOByteVector const &_Data);

		fp64 fg_ProcessLaunch_GetRunningTime(void *_pLaunch);
		umint fg_ProcessLaunch_GetID(void *_pLaunch);
		void fg_ProcessLaunch_Stop(void *_pLaunch);
#ifndef DPlatformFamily_Windows
		void fg_ProcessLaunch_Signal(void *_pLaunch, int32 _Signal);
#endif
		void fg_ProcessLaunch_StopGroup(void *_pLaunch);
		void fg_ProcessLaunch_TerminateTree(void *_pLaunch);

		umint fg_Process_GetMaxFilesPerProc();
		void fg_Process_AllowParentToDebug();

		void fg_Process_WaitForTermination();
		void fg_Process_KeepTerminationRequest();
		void fg_Process_EndOnTerminationRequest();
		void fg_Process_AbortWaitForTermination();

		COnScopeExitShared fg_Process_WaitForTermination(NFunction::TCFunction<void ()> &&_fOnTerminate);

		NProcess::CProcessStatistics fg_ProcessLaunch_GetExecutionStatistics(void *_pLaunch);
		NProcess::CProcessStatistics fg_ProcessLaunch_GetMemoryStatistics(void *_pLaunch);
		NProcess::CProcessStatistics fg_ProcessLaunch_GetOverallExecutionStatistics(void *_pLaunch);
		NProcess::CProcessStatistics fg_ProcessLaunch_GetOverallMemoryStatistics(void *_pLaunch);

		void fg_ProcessLaunch_CancelAll();

		NMib::NProcess::EProcessElevation fg_Process_GetElevation();

		void fg_Process_RegisterURLHandler(NMib::NStr::CStr const &_Protocol, NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params);
		void fg_Process_DeRegisterURLHandler(NMib::NStr::CStr const &_Protocol);

		// If a platform requires a user identifiable name for a startup entry _Name will be used.
		// If _Name is empty the registered name of the application is used.
		void fg_Process_RegisterAtStartup(NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params, NMib::NStr::CStr const &_Name = NMib::NStr::CStr());
		void fg_Process_DeRegisterAtStartup(NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params, NMib::NStr::CStr const &_Name = NMib::NStr::CStr());

		void fg_Process_GetVersionInfo(NMib::NStr::CStr const &_File, NProcess::CVersionInfo &_VersionInfo);

		NMib::NStr::CStr fg_Process_GetOperatingSystemTag(int32 _MajorMax, int32 _MinorMax);
		NMib::NStr::CStr fg_Process_GetOperatingSystemDescription();
	}
}

#ifndef DMibPNoShortCuts
using namespace NMib::NProcess;
#endif

#include "Malterlib_Process_Platform.hpp"
