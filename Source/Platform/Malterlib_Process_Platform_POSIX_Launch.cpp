// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include "Malterlib_Process_Platform_POSIX_Launch.h"
#include "Malterlib_Process_Platform_POSIX_LaunchLimiter.h"
#include "Malterlib_Process_Platform_POSIX_PlatformSpecific.h"

#include <Mib/Core/PlatformSpecific/PosixFilePath>
#include <Mib/Core/PlatformSpecific/PosixErrNo>
#include <Mib/Core/PlatformSpecific/PosixFork>
#ifdef DPlatformFamily_Linux
#	include <Mib/Core/PlatformSpecific/LinuxOptional>
#endif
#ifdef DPlatformFamily_macOS
#	include <Mib/Core/PlatformSpecific/MacOSQualityOfService>
#endif
#include <Mib/Process/ProcessLaunch>

extern "C"
{
#include <sys/types.h>
}

#include <sys/resource.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#ifdef DPlatformFamily_Linux
#	include <linux/sysctl.h>
#else
#	include <sys/sysctl.h>
#endif

#include <sys/types.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <poll.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ptrace.h>
#include <sys/ioctl.h>

#ifdef DPlatformFamily_macOS
#	include <libproc.h>
#	include <pthread/spawn.h>

extern "C"
{
	int posix_spawnattr_set_uid_np(posix_spawnattr_t const * __restrict _pAttributes, uid_t _UserID) __API_AVAILABLE(macos(10.15), ios(13.0), tvos(13.0), watchos(6.0));
	int posix_spawnattr_set_gid_np(posix_spawnattr_t const * __restrict _pAttributes, gid_t _GroupID) __API_AVAILABLE(macos(10.15), ios(13.0), tvos(13.0), watchos(6.0));
}
#endif

#ifdef DPlatformFamily_Linux
#	include <gnu/libc-version.h>
#endif

#ifdef DPlatformFamily_Linux
namespace NLocal
{
	extern int (*g_fPosixSpawnFileActionsAddchdirNP)(posix_spawn_file_actions_t * __restrict _pFileActions, char const * __restrict _pPath) __THROW __nonnull((1, 2));
}
#endif

namespace NMib::NProcess::NPlatform
{
	namespace
	{
		template <umint tf_nPollSlots>
		void fg_AddReadPoll(pollfd (&o_ToPoll)[tf_nPollSlots], int &o_nPoll, int _FileDes)
		{
			DMibFastCheck(umint(o_nPoll) < tf_nPollSlots);
			o_ToPoll[o_nPoll].fd = _FileDes;
			o_ToPoll[o_nPoll].events = POLLRDNORM;
			o_ToPoll[o_nPoll].revents = 0;
			++o_nPoll;
		}

		fp64 fg_TimeValToSeconds(timeval const &_Time)
		{
			return fp64(_Time.tv_sec) + fp64(_Time.tv_usec) * fp64(0.000001);
		}

		void fg_ConvertMemoryStatistics(CProcessStatistics &_Dest, rusage const &_Info)
		{
			if (_Info.ru_maxrss)
#ifdef DPlatformFamily_macOS
				_Dest.m_Statistics("Max resident size", CProcessStat(EProcessStatUnit_Bytes, _Info.ru_maxrss, 1024 * 1024));
#else
				_Dest.m_Statistics("Max resident size", CProcessStat(EProcessStatUnit_Bytes, _Info.ru_maxrss * 1024, 1024 * 1024));
#endif

			if (_Info.ru_ixrss)
				_Dest.m_Statistics("Shared text segment", CProcessStat(EProcessStatUnit_Bytes, _Info.ru_ixrss * 1024, 1024 * 1024));

			if (_Info.ru_idrss)
				_Dest.m_Statistics("Unshared text segment", CProcessStat(EProcessStatUnit_Bytes, _Info.ru_idrss * 1024, 1024 * 1024));

			if (_Info.ru_isrss)
				_Dest.m_Statistics("Unshared stack segment", CProcessStat(EProcessStatUnit_Bytes, _Info.ru_idrss * 1024, 1024 * 1024));

			if (_Info.ru_minflt)
				_Dest.m_Statistics("Soft page faults", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.ru_minflt, 1, "faults"));

			if (_Info.ru_majflt)
				_Dest.m_Statistics("Hard page faults", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.ru_majflt, 1, "faults"));

			if (_Info.ru_nswap)
				_Dest.m_Statistics("Application swapped", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.ru_nswap, 1, "times"));
		}

#ifdef DPlatformFamily_macOS
		void fg_ConvertMemoryStatistics(CProcessStatistics &_Dest, proc_taskinfo const &_Info)
		{
			_Dest.m_Statistics("Virtual size", CProcessStat(EProcessStatUnit_Bytes, _Info.pti_virtual_size, 1024 * 1024));
			_Dest.m_Statistics("Resident size", CProcessStat(EProcessStatUnit_Bytes, _Info.pti_resident_size, 1024 * 1024));

			if (_Info.pti_faults)
				_Dest.m_Statistics("Page faults", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.pti_faults, 1, "faults"));

			if (_Info.pti_pageins)
				_Dest.m_Statistics("Page ins", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.pti_pageins, 1, "faults"));

			if (_Info.pti_cow_faults)
				_Dest.m_Statistics("Page faults COW", CProcessStat(EProcessStatUnit_GeneralNumber, _Info.pti_cow_faults, 1, "faults"));
		}
#endif

		void fg_ConvertExecutionStatistics
			(
				CProcessStatistics &_Dest
				, rusage const &_Info
#ifdef DPlatformFamily_macOS
				, proc_taskallinfo const *_pProcInfo
#endif
			)
		{
			fp64 RunTime = 0.0;
#ifdef DPlatformFamily_macOS
			if (_pProcInfo && _pProcInfo->pbsd.pbi_start_tvsec)
			{
				static constexpr NTime::CTime c_EpochStart = NTime::CTimeConvert::fs_CreateTimeConstExpr(1970, 1, 1);
				int64 Seconds = _pProcInfo->pbsd.pbi_start_tvsec;
				fp64 Fraction = fp64(_pProcInfo->pbsd.pbi_start_tvusec) / fp64(1000000);
				NTime::CTime StartTime = c_EpochStart + NTime::CTimeSpanConvert_BabylonianCommon::fs_CreateSpan(0, 0, 0, 0, Seconds, Fraction);

				RunTime = (NTime::CTime::fs_NowUTC() - StartTime).f_GetSecondsFraction();
			}
#endif

			fp64 UserTime = fg_TimeValToSeconds(_Info.ru_utime);
			fp64 SystemTime = fg_TimeValToSeconds(_Info.ru_stime);

			if (RunTime > 0.0)
			{
				_Dest.m_Statistics("CPU utilization Total", CProcessStat(EProcessStatUnit_Fraction, (SystemTime + UserTime) / RunTime));
				_Dest.m_Statistics("CPU utilization User", CProcessStat(EProcessStatUnit_Fraction, UserTime / RunTime));
				_Dest.m_Statistics("CPU utilization Kernel", CProcessStat(EProcessStatUnit_Fraction, SystemTime / RunTime));
			}
			else
			{
				_Dest.m_Statistics("CPU time Total", CProcessStat(EProcessStatUnit_Seconds, UserTime + SystemTime, 0.001));
				_Dest.m_Statistics("CPU time User", CProcessStat(EProcessStatUnit_Seconds, UserTime, 0.001));
				_Dest.m_Statistics("CPU time Kernel", CProcessStat(EProcessStatUnit_Seconds, SystemTime, 0.001));
			}

			auto ContextSwitches = _Info.ru_nvcsw + _Info.ru_nivcsw;
			if (ContextSwitches)
				_Dest.m_Statistics("Context switches", CProcessStat(EProcessStatUnit_GeneralNumber, ContextSwitches, 1, "times"));
		}

#ifdef DPlatformFamily_macOS
		void fg_ConvertExecutionStatistics(CProcessStatistics &_Dest, proc_taskallinfo const &_ProcInfo)
		{
			fp64 RunTime = 0.0;
			if (_ProcInfo.pbsd.pbi_start_tvsec)
			{
				static constexpr NTime::CTime c_EpochStart = NTime::CTimeConvert::fs_CreateTimeConstExpr(1970, 1, 1);
				int64 Seconds = _ProcInfo.pbsd.pbi_start_tvsec;
				fp64 Fraction = fp64(_ProcInfo.pbsd.pbi_start_tvusec) / fp64(1000000);
				NTime::CTime StartTime = c_EpochStart + NTime::CTimeSpanConvert_BabylonianCommon::fs_CreateSpan(0, 0, 0, 0, Seconds, Fraction);

				RunTime = (NTime::CTime::fs_NowUTC() - StartTime).f_GetSecondsFraction();
			}

			fp64 UserTime = fp64(_ProcInfo.ptinfo.pti_total_user) / fp64(1000000000.0);
			fp64 SystemTime = fp64(_ProcInfo.ptinfo.pti_total_system) / fp64(1000000000.0);

			if (RunTime > 0.0)
			{
				_Dest.m_Statistics("CPU utilization Total", CProcessStat(EProcessStatUnit_Fraction, (SystemTime + UserTime) / RunTime));
				_Dest.m_Statistics("CPU utilization User", CProcessStat(EProcessStatUnit_Fraction, UserTime / RunTime));
				_Dest.m_Statistics("CPU utilization Kernel", CProcessStat(EProcessStatUnit_Fraction, SystemTime / RunTime));
			}
			else
			{
				_Dest.m_Statistics("CPU time Total", CProcessStat(EProcessStatUnit_Seconds, UserTime + SystemTime, 0.001));
				_Dest.m_Statistics("CPU time User", CProcessStat(EProcessStatUnit_Seconds, UserTime, 0.001));
				_Dest.m_Statistics("CPU time Kernel", CProcessStat(EProcessStatUnit_Seconds, SystemTime, 0.001));
			}

			auto ContextSwitches = _ProcInfo.ptinfo.pti_csw;
			if (ContextSwitches)
				_Dest.m_Statistics("Context switches", CProcessStat(EProcessStatUnit_GeneralNumber, ContextSwitches, 1, "times"));
		}
#endif
	}

	struct CSubSystem_Process_Platform_POSIX_Launch : public CSubSystem
	{
		~CSubSystem_Process_Platform_POSIX_Launch();

		void f_DestroyThreadSpecific() override;

		NThread::CMutual m_LaunchesLock;
		NThread::CMutual m_ExecPipeLock; // Held by a forking launch from the creation of its exec pipe until the parent has closed the write end
		DMibListLinkDS_List(CProcessLaunchLink, m_Link) m_Launches;
	};

	CSubSystem_Process_Platform_POSIX_Launch::~CSubSystem_Process_Platform_POSIX_Launch()
	{
		DMibLock(m_LaunchesLock);
		DMibFastCheck(m_Launches.f_IsEmpty()); // Process launches are still active
	}

	void CSubSystem_Process_Platform_POSIX_Launch::f_DestroyThreadSpecific()
	{
		fg_ProcessLaunch_CancelAll();
	}

	constinit TCSubSystem<CSubSystem_Process_Platform_POSIX_Launch, ESubSystemDestruction_BeforeMemoryManager> g_SubSystem_Process_Platform_POSIX_Launch = {DAggregateInit};

	auto fg_FindExecutable(NStr::CStr const &_Path, bool _bAllowLocate, NMib::NFile::EFileAttrib _Type, NContainer::TCVector<NStr::CStr> const &_ExtraPaths, NStr::CStr const &_LocalPaths)
		-> NStr::CStr
	{
		auto fExistsAndHasRightAttribs = [&](NStr::CStr const &_Path)
			{
				if (!NFile::CFile::fs_IsPathAbsolute(_Path))
					return false;
				if (!NMib::NFile::CFile::fs_FileExists(_Path, _Type))
					return false;
				auto Attribs = NMib::NFile::CFile::fs_GetAttributes(_Path);
				return (Attribs & _Type) == _Type;
			}
		;

		if (_Path.f_FindChars("/") >= 0)
		{
			NStr::CStr FullPath = NFile::NPlatform::fg_ConvertToPOSIXPath(_Path, true);
			if (fExistsAndHasRightAttribs(FullPath))
				return FullPath;

			return _Path;
		}

		if (!_bAllowLocate)
			return _Path;

		for (umint iSearch = 0; iSearch < 2; ++iSearch)
		{
			NStr::CStr Path;
			if (iSearch == 0)
				Path = _LocalPaths;
			else
				Path = fg_GetSys()->f_GetEnvironmentVariable("PATH");
			for (auto const &ThisPath : Path.f_Split<true>(":"))
			{
				if (!NFile::CFile::fs_IsPathAbsolute(ThisPath))
					continue;

				NStr::CStr ExecutablePath = NMib::NFile::CFile::fs_AppendPath(ThisPath, _Path);
				if (fExistsAndHasRightAttribs(ExecutablePath))
					return NFile::NPlatform::fg_ConvertToPOSIXPath(ExecutablePath, false);
			}
		}
		for (auto &Path : _ExtraPaths)
		{
			if (!NFile::CFile::fs_IsPathAbsolute(Path))
				continue;

			NStr::CStr ExecutablePath = NMib::NFile::CFile::fs_AppendPath(Path, _Path);
			if (fExistsAndHasRightAttribs(ExecutablePath))
				return NFile::NPlatform::fg_ConvertToPOSIXPath(ExecutablePath, false);
		}

		return _Path;
	}

	NStr::CStr fg_FindExecutable(NStr::CStr const &_Path, bool _bAllowLocate)
	{
		return fg_FindExecutable(_Path, _bAllowLocate, NMib::NFile::EFileAttrib_File | NMib::NFile::EFileAttrib_Executable, {}, {});
	}

	CPOSIXLaunchContext::CPOSIXLaunchContext()
		: mp_bStarted(false)
		, mp_NeedTermination(EProcessLaunchCloseFlag_None)
		, mp_bClosed(false)
		, mp_bNeedWait(false)
		, mp_ProcessID(-1)
		, mp_bReaped(0)
		, mp_ExitTime(-1.0)
		, mp_StdinWrite(-1)
		, mp_StdoutRead(-1)
		, mp_StderrRead(-1)
		, mp_WakeupPipeRead(-1)
		, mp_WakeupPipeWrite(-1)
	{
		mp_TimeSinceStart.f_Start();

		auto &SubSystem = *g_SubSystem_Process_Platform_POSIX_Launch;
		{
			DMibLock(SubSystem.m_LaunchesLock);
			SubSystem.m_Launches.f_Insert(this);
		}
	}

	CPOSIXLaunchContext::~CPOSIXLaunchContext()
	{
		fp_Close();
		{
			DMibLock(mp_NeedTerminationLock);
			fp_DestroyPipe(mp_WakeupPipeRead);
			fp_DestroyPipe(mp_WakeupPipeWrite);
			fp_DestroyPipe(mp_StdInCancelPipeRead);
			fp_DestroyPipe(mp_StdInCancelPipeWrite);
		}
		auto &SubSystem = *g_SubSystem_Process_Platform_POSIX_Launch;
		{
			DMibLock(SubSystem.m_LaunchesLock);
			SubSystem.m_Launches.f_Remove(this);
		}
	}

	CProcessStatistics CPOSIXLaunchContext::f_OverallMemoryStatistics() const
	{
		CProcessStatistics Return;

		DMibLock(mp_OverallStatsLock);
		if (mp_Overall_RUsage)
			fg_ConvertMemoryStatistics(Return, *mp_Overall_RUsage);
		return Return;
	}

	CProcessStatistics CPOSIXLaunchContext::f_OverallExecutionStatistics() const
	{
		CProcessStatistics Return;

		DMibLock(mp_OverallStatsLock);
		if (mp_Overall_RUsage)
		{
			fg_ConvertExecutionStatistics
				(
					Return
					, *mp_Overall_RUsage
#ifdef DPlatformFamily_macOS
					, mp_Overall_TaskInfo ? &*mp_Overall_TaskInfo : nullptr
#endif
				)
			;
		}

		return Return;
	}

	bool CPOSIXLaunchContext::f_RedirectStdInWrite(int &_Pipe, NMib::NStr::CStr &_Errors)
	{
		if (mp_StdinWrite != -1)
			fp_DestroyPipe(mp_StdinWrite);
		{
			DMibLock(mp_PipeLock);
			mp_StdinWrite = dup(_Pipe);
		}
		fp_DestroyPipe(_Pipe);

		if (mp_StdinWrite == -1)
		{
			_Errors += NMib::NPlatform::fg_FormatErrno("dup2 (launch process stdin pipe)", errno);
			return false;
		}

		return true;
	}

	void CPOSIXLaunchContext::fp_DestroyPipe(int &_Handle)
	{
		if (_Handle != -1)
		{
			close(_Handle);
			_Handle = -1;
		}
	}

	NStr::CStr CPOSIXLaunchContext::f_GetThreadName()
	{
		return "CPOSIXLaunchContext";
	}

	bool CPOSIXLaunchContext::f_DestroyThread()
	{
		if (m_RefCount.f_Decrease(DIfRefCountDebugging(m_DebugSelfThreadRef)) == 0)
		{
			fg_DeleteObject(NMemory::CDefaultAllocator(), this);
			return true;
		}
		return false;
	}

	bool fg_CreatePipe(int &_Read, int &_Write)
	{
		DMibFastCheck(_Read == -1);
		DMibFastCheck(_Write == -1);
		int Pipes[2];
#ifndef DPlatformFamily_macOS
		if (NLocal::g_fPipe2)
		{
			if (NLocal::g_fPipe2(Pipes, O_CLOEXEC))
				return false;
		}
		else
#endif
		{
			// We need to make sure that we protect the pipes against being included in other processes
			DMibLock(NMib::NPlatform::fg_ForkLock());
			if (pipe(Pipes))
				return false;

			fcntl(Pipes[0], F_SETFD, fcntl(Pipes[0], F_GETFD) | FD_CLOEXEC);
			fcntl(Pipes[1], F_SETFD, fcntl(Pipes[1], F_GETFD) | FD_CLOEXEC);
		}

#ifdef F_SETNOSIGPIPE
		fcntl(Pipes[0], F_SETNOSIGPIPE, 1);
		fcntl(Pipes[1], F_SETNOSIGPIPE, 1);
#endif

		_Read = Pipes[0];
		_Write = Pipes[1];
		return true;
	}

#ifdef DPlatformFamily_Linux
	namespace
	{
		NAtomic::TCAtomic<int32> g_FastPosixSpawn = 2;
		bool fg_GLibcSupportsFastPosixSpawn()
		{
			auto CurrentValue = g_FastPosixSpawn.f_Load(NAtomic::gc_MemoryOrder_Relaxed);
			if (CurrentValue < 2)
				return !!CurrentValue;

			int32 MajorVersion = 0;
			int32 MinorVersion = 0;
			(NStr::CStr::CParse("{}.{}") >> MajorVersion >> MinorVersion).f_Parse(gnu_get_libc_version());

			if (MajorVersion > 2)
				return !!(g_FastPosixSpawn = 1);
			if (MajorVersion == 2 && MinorVersion >= 24)
				return !!(g_FastPosixSpawn = 1);

			return !!(g_FastPosixSpawn = 0);
		}
	}
#endif

	bool CPOSIXLaunchContext::fp_LaunchChild(int &_StdOutRead, int &_StdOutWrite, int &_StdInRead, int &_StdInWrite, int &_StdErrRead, int &_StdErrWrite, NStr::CStr &_Errors)
	{
		NStr::CStr Program = mp_LastLaunchOptions.m_Target;

#ifdef DPlatformFamily_Linux

		if (mp_LastLaunchOptions.m_LaunchType == NProcess::EProcessLaunchType_Document || mp_LastLaunchOptions.m_LaunchType == NProcess::EProcessLaunchType_URL)
		{
			if (!fg_Linux_LaunchDocumentOrURL(mp_LastLaunchOptions, Program, _Errors))
				return false;
		}
		else if (mp_LastLaunchOptions.m_Elevation == NProcess::EProcessLaunchElevation_Elevate)
		{
			if (!fg_Linux_LaunchExecutableWithRoot(this, mp_LastLaunchOptions, Program, _StdErrRead, _StdErrWrite, _StdInRead, _StdInWrite, _Errors))
				return false;
		}
#endif

#ifndef DPlatformFamily_Linux
		if (mp_LastLaunchOptions.m_LaunchType == NProcess::EProcessLaunchType_Document || mp_LastLaunchOptions.m_LaunchType == NProcess::EProcessLaunchType_URL)
		{
			if (mp_LastLaunchOptions.m_bSandboxed)
			{
				_Errors += "Launching sandboxed not supported for document/URL launches implemented\n";
				return false;
			}

#	ifdef DPlatformFamily_macOS
			if (mp_LastLaunchOptions.m_Operation == "open folder")
				return fg_MacOS_LaunchFinder(mp_LastLaunchOptions, mp_ProcessID, _Errors);

			bool bRet = fg_MacOS_LaunchDocument(mp_LastLaunchOptions, mp_ProcessID, _Errors);
			return bRet;

			_Errors += "Launching document is not implemented\n";
			return false;
#	endif
		}
		else
#endif
		if (mp_LastLaunchOptions.m_Elevation == EProcessLaunchElevation_Elevate)
		{
			if (mp_LastLaunchOptions.m_bSandboxed)
			{
				_Errors += "Launching sandboxed not supported for elevation launches implemented\n";
				return false;
			}
#ifdef DPlatformFamily_macOS
			fp_DestroyPipe(_StdErrWrite);
			fp_DestroyPipe(_StdErrRead);

			bool bRetVal = fg_MacOS_LaunchExecutableWithRoot(mp_LastLaunchOptions, mp_ProcessID, _StdOutRead, _StdInWrite, _Errors);

			if (bRetVal)
			{
				DMibLock(mp_PipeLock);
				mp_StdinWrite = _StdInWrite;
				mp_StdoutRead = _StdOutRead;
				_StdInWrite = -1;
				_StdOutRead = -1;
				fp_DestroyPipe(_StdInRead);
				fp_DestroyPipe(_StdOutWrite);
			}

			return bRetVal;
#else
			_Errors += "Launching elevated is not implemented" DMibNewLine;
			return false;
#endif
		}
		else if (mp_LastLaunchOptions.m_Elevation == EProcessLaunchElevation_DeElevate)
		{
			if (mp_LastLaunchOptions.m_bSandboxed)
			{
				_Errors += "Launching sandboxed not supported for de-elevation launches implemented\n";
				return false;
			}
			_Errors += "Launching de-elevated is not implemented\n";
			return false;
		}
		else
		{
			NStr::CStr LocalPaths;
			if (auto pPath = mp_LastLaunchOptions.m_Environment.f_FindEqual("PATH"))
				LocalPaths = *pPath;

			try
			{
#ifdef DPlatformFamily_macOS
				NStr::CStr OriginalProgram = Program;
				Program = fg_FindExecutable(Program, mp_LastLaunchOptions.m_bAllowExecutableLocate, NMib::NFile::EFileAttrib_Directory, {}, LocalPaths);
				if (Program.f_FindChars("/") >= 0 && NMib::NFile::CFile::fs_FileExists(Program, NMib::NFile::EFileAttrib_Directory))
				{
					if (NMib::NFile::CFile::fs_GetExtension(Program).f_CmpNoCase("app") == 0)
					{
						if (mp_LastLaunchOptions.m_bSandboxed)
						{
							_Errors += "Launching sandboxed not supported for app-bundle launches implemented\n";
							return false;
						}
						auto NewLaunchOptions = mp_LastLaunchOptions;
						NewLaunchOptions.m_Target = Program;
						return fg_MacOS_LaunchUIExecutable(NewLaunchOptions, mp_ProcessID, _Errors);
					}
				}

				Program = fg_FindExecutable
					(
						OriginalProgram
						, mp_LastLaunchOptions.m_bAllowExecutableLocate
						, NMib::NFile::EFileAttrib_File | NMib::NFile::EFileAttrib_Executable
						, {}
						, LocalPaths
					)
				;
#else
				Program = fg_FindExecutable(Program, mp_LastLaunchOptions.m_bAllowExecutableLocate, NMib::NFile::EFileAttrib_File | NMib::NFile::EFileAttrib_Executable, {}, LocalPaths);
#endif
				if (Program.f_FindChars("/") < 0)
				{
					_Errors += NStr::fg_Format("Failed to find an executable for '{}'\n", Program);

					return false;
				}
			}
			catch (NException::CException const &_Exception)
			{
				_Errors += NMib::NStr::CStr::CFormat("Error finding executable: {}\n") << _Exception.f_GetErrorStr();
				return false;
			}

			mp_ProcessID.f_Store(-1);

			uid_t RunAsUser = -1;
			gid_t RunAsGroup = -1;

			try
			{
				if (mp_LastLaunchOptions.m_bMakeEffectiveUserReal)
					RunAsUser = geteuid();
				else if (!mp_LastLaunchOptions.m_RunAsUser.f_IsEmpty())
				{
					NStr::CStr UserID;
					if (!NSys::fg_UserManagement_UserExists(mp_LastLaunchOptions.m_RunAsUser, UserID))
					{
						_Errors += NMib::NStr::CStr::CFormat("User '{}' does not exist") << mp_LastLaunchOptions.m_RunAsUser;
						return false;
					}
					RunAsUser = UserID.f_ToInt(uid_t(-1));
				}

				if (mp_LastLaunchOptions.m_bMakeEffectiveGroupReal)
					RunAsGroup = getegid();
				else if (!mp_LastLaunchOptions.m_RunAsGroup.f_IsEmpty())
				{
					NStr::CStr GroupID;
					if (!NSys::fg_UserManagement_GroupExists(mp_LastLaunchOptions.m_RunAsGroup, GroupID))
					{
						_Errors += NMib::NStr::CStr::CFormat("Group '{}' does not exist") << mp_LastLaunchOptions.m_RunAsGroup;
						return false;
					}
					RunAsGroup = GroupID.f_ToInt(gid_t(-1));
				}
			}
			catch (NException::CException const &_Exception)
			{
				_Errors += NMib::NStr::CStr::CFormat("Error getting user/group ID to run as: {}\n") << _Exception.f_GetErrorStr();
				return false;
			}

			NStr::CStr Chroot;

			auto fConvertChrootPath = [&](NStr::CStr const &_Path) -> NStr::CStr
				{
					NStr::CStr CanonicalPath = _Path;
					if (Chroot.f_IsEmpty())
						return CanonicalPath;
					if (_Path.f_StartsWith(Chroot))
					{
						NStr::CStr Return = CanonicalPath.f_Extract(Chroot.f_GetLen());
						if (Return.f_IsEmpty())
							Return = "/";
						DMibTrace("Chroot path: {} -> {}\n", CanonicalPath, Return);
						return Return;
					}
					DMibTrace("Chroot path: {}\n", CanonicalPath);
					return CanonicalPath;
				}
			;

			if (mp_LastLaunchOptions.m_bSandboxed)
			{
				auto pRoot = mp_LastLaunchOptions.m_SandboxRoots.f_FindEqual(NStr::CStr());
				if (pRoot)
					Chroot = *pRoot;
			}

			NStr::CStr ProgramToLaunch = fConvertChrootPath(Program);
			NStr::CStr ProgramToLaunchNoHelper = ProgramToLaunch;

			bool bCanSpawnChdir = false;
			bool bCanSpawnUID = false;
			bool bCanSpawnGID = false;

#ifdef DPlatformFamily_Linux
			if (NLocal::g_fPosixSpawnFileActionsAddchdirNP)
				bCanSpawnChdir = true;
#elifdef DPlatformFamily_macOS
			if (__builtin_available(macOS 10.15, *))
				bCanSpawnChdir = true;
			if (__builtin_available(macOS 10.15, *))
			{
				bCanSpawnUID = true;
				bCanSpawnGID = true;
			}
#endif

			bool bNeedsTwoPhaseSpawn
				= (!mp_LastLaunchOptions.m_WorkingDirectory.f_IsEmpty() && mp_LastLaunchOptions.m_WorkingDirectory != NSys::NFile::fg_GetCurrentDirectory() && !bCanSpawnChdir)
				|| mp_LastLaunchOptions.m_LaunchPriority != EExecutionPriority_Default
				|| !mp_LastLaunchOptions.m_Limits.f_IsEmpty()
				|| !Chroot.f_IsEmpty()
				|| (RunAsGroup != gid_t(-1) && !bCanSpawnGID)
				|| (RunAsUser != uid_t(-1) && !bCanSpawnUID)
#ifdef DPlatformFamily_macOS
				|| (RunAsUser != uid_t(-1) && RunAsUser != uid_t(0) && mp_LastLaunchOptions.m_bLaunchInUserSession)
#endif
			;

			bool bShouldSpawn = !mp_LastLaunchOptions.m_bForceFork;

#ifdef DPlatformFamily_Linux
			if (!fg_GLibcSupportsFastPosixSpawn())
				bShouldSpawn = false; // Would use fork anyway
#endif

			NStr::CStr SpawnHelperExecutable = NFile::CFile::fs_GetProgramDirectory() / "MalterlibHelper";
			if (bShouldSpawn && bNeedsTwoPhaseSpawn)
			{
				if (!NFile::CFile::fs_FileExists(SpawnHelperExecutable))
				{
					bNeedsTwoPhaseSpawn = false;
					bShouldSpawn = false;
				}
			}
			else if (!mp_LastLaunchOptions.m_bLaunchInUserSession)
				bNeedsTwoPhaseSpawn = false;

			NStr::CStr WorkingDirectory;

			NContainer::TCVector<NStr::CStr> Parameters;
			NContainer::TCVector<ch8 *> ParametersList;

			NStr::CStr ChrootLaunchHelper;
			NStr::CStr UserIDForLaunch;
			NStr::CStr ProgramToLaunchCopy;

			if (!Chroot.f_IsEmpty())
			{
				ChrootLaunchHelper = fg_FindExecutable
					(
						"MalterlibSandBox_" DMibStringize(DArchitecture)
						, true
						, NMib::NFile::EFileAttrib_File | NMib::NFile::EFileAttrib_Executable
						, {}
						, LocalPaths
					)
				;

				if (ChrootLaunchHelper.f_FindChars("/") < 0)
				{
					_Errors += NStr::fg_Format("Failed to find the sandbox launch helper '{}'\n", ChrootLaunchHelper);

					return false;
				}

				if (!mp_LastLaunchOptions.m_WorkingDirectory.f_IsEmpty())
					WorkingDirectory = fConvertChrootPath(mp_LastLaunchOptions.m_WorkingDirectory);
				else
					WorkingDirectory = fConvertChrootPath(NMib::NFile::CFile::fs_GetCurrentDirectory());

				ParametersList.f_Insert(ChrootLaunchHelper.f_GetStrUniqueWritable());
				if (bNeedsTwoPhaseSpawn)
					ParametersList.f_Insert(Parameters.f_Insert("--malterlib-launch").f_GetStrUniqueWritable());

				ParametersList.f_Insert(Chroot.f_GetStrUniqueWritable());
				ParametersList.f_Insert(WorkingDirectory.f_GetStrUniqueWritable());

				if (mp_LastLaunchOptions.m_bCopyRootToSandbox)
					ParametersList.f_Insert((char *)"1");
				else
					ParametersList.f_Insert((char *)"0");

				ParametersList.f_Insert(ProgramToLaunch.f_GetStrUniqueWritable());
			}
			else
			{
				if (!mp_LastLaunchOptions.m_WorkingDirectory.f_IsEmpty())
					WorkingDirectory = fConvertChrootPath(mp_LastLaunchOptions.m_WorkingDirectory);

				if (bNeedsTwoPhaseSpawn)
					ProgramToLaunch = SpawnHelperExecutable;

#ifdef DPlatformFamily_macOS
				if (RunAsUser != uid_t(-1) && RunAsUser != uid_t(0) && mp_LastLaunchOptions.m_bLaunchInUserSession)
				{
					UserIDForLaunch = NStr::CStr::fs_ToStr(RunAsUser);

					ProgramToLaunchCopy = ProgramToLaunch;
					ProgramToLaunch = "/bin/launchctl";

					ParametersList.f_Insert((char *)"/bin/launchctl");
					ParametersList.f_Insert((char *)"asuser");
					ParametersList.f_Insert(UserIDForLaunch.f_GetStrUniqueWritable());
					ParametersList.f_Insert(ProgramToLaunchCopy.f_GetStrUniqueWritable());
				}
				else
#endif
				{
					ParametersList.f_Insert(ProgramToLaunchNoHelper.f_GetStrUniqueWritable());
				}

				if (bNeedsTwoPhaseSpawn)
					ParametersList.f_Insert(Parameters.f_Insert("--malterlib-launch").f_GetStrUniqueWritable());
			}

			NStr::CStr Params = mp_LastLaunchOptions.m_Parameters;
			while (!Params.f_IsEmpty())
			{
				NStr::CStr Param = fg_GetStrSepEscaped(Params, " ");
				ParametersList.f_Insert(Parameters.f_Insert(Param).f_GetStrUniqueWritable());
			}

			ParametersList.f_Insert((ch8 *)nullptr);

			DMibSafeCheck(mp_ProcessID.f_Load() == -1, "Error");

			NContainer::TCVector<NStr::CStr> Env;
			NContainer::TCVector<ch8 *> EnvList;

			auto fConvertProcessLimitToRLimit = [&](EProcessLimit _Limit, NStr::CStr &o_Error)
				{
					int RLimit = 0;
					switch (_Limit)
					{
					case EProcessLimit_CoreDumpSize: RLimit = RLIMIT_CORE; break;
					case EProcessLimit_CpuTime: RLimit = RLIMIT_CPU; break;
					case EProcessLimit_DataSegment: RLimit = RLIMIT_DATA; break;
					case EProcessLimit_FileSize: RLimit = RLIMIT_FSIZE; break;
					case EProcessLimit_LockedMemory: RLimit = RLIMIT_MEMLOCK; break;
					case EProcessLimit_OpenedFiles: RLimit = RLIMIT_NOFILE; break;
					case EProcessLimit_Threads: RLimit = RLIMIT_NPROC; break;
					case EProcessLimit_ResidentMemory: RLimit = RLIMIT_RSS; break;
					case EProcessLimit_StackSize: RLimit = RLIMIT_STACK; break;
#ifdef DPlatformFamily_Linux
					case EProcessLimit_VirtualAddressSpace: RLimit = RLIMIT_AS; break;
					case EProcessLimit_MessageQueueSize: RLimit = RLIMIT_MSGQUEUE; break;
					case EProcessLimit_NiceValue: RLimit = RLIMIT_NICE; break;
					case EProcessLimit_RealtimePriority: RLimit = RLIMIT_RTPRIO; break;
					case EProcessLimit_RealtimeTime: RLimit = RLIMIT_RTTIME; break;
					case EProcessLimit_SignalsPending: RLimit = RLIMIT_SIGPENDING; break;
#endif
					default:
						{
							using namespace NStr;
							o_Error = "Unsupported limit {} when setting limits in forked process"_f << _Limit;
						}
						break;
					}

					return RLimit;
				}
			;

			if (bNeedsTwoPhaseSpawn)
			{
				using namespace NStr;

				EnvList.f_Insert(Env.f_Insert("MalterlibLaunch=true").f_GetStrUniqueWritable());
				if (ChrootLaunchHelper)
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_Executable={}"_f << ChrootLaunchHelper).f_GetStrUniqueWritable());
				else
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_Executable={}"_f << ProgramToLaunchNoHelper).f_GetStrUniqueWritable());

				if (Chroot.f_IsEmpty() && !WorkingDirectory.f_IsEmpty() && WorkingDirectory != NSys::NFile::fg_GetCurrentDirectory())
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_WorkingDirectory={}"_f << WorkingDirectory).f_GetStrUniqueWritable());

				if (mp_LastLaunchOptions.m_LaunchPriority != EExecutionPriority_Default)
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_Priority={}"_f << int32(mp_LastLaunchOptions.m_LaunchPriority)).f_GetStrUniqueWritable());

				CStr Limits;
				for (auto iLimit = mp_LastLaunchOptions.m_Limits.f_GetIterator(); iLimit; ++iLimit)
				{
					CStr Error;
					int RLimit = fConvertProcessLimitToRLimit(iLimit.f_GetKey(), Error);
					if (Error)
					{
						_Errors += Error;
						_Errors += "\n";
						return false;
					}

					if (iLimit->f_IsMaxUnchaned() && iLimit->f_IsUnchaned())
						continue;

					Limits += "<{}"_f << RLimit;

					if (!iLimit->f_IsMaxUnchaned())
					{
						if (iLimit->f_IsMaxUnlimited())
							Limits += "=Max({})"_f << RLIM_INFINITY;
						else
							Limits += "=Max({})"_f << iLimit->m_MaxValue;
					}

					if (!iLimit->f_IsUnchaned())
					{
						if (iLimit->f_IsUnlimited())
							Limits += "=Cur({})"_f << RLIM_INFINITY;
						else
							Limits += "=Cur({})"_f << iLimit->m_Value;
					}

					Limits += ">";
				}

				if (Limits)
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_Limits={}"_f << Limits).f_GetStrUniqueWritable());

				// Group needs to be set first as permissions to change group and user will be lost after setting user
				if (RunAsGroup != gid_t(-1))
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_SetGid={}"_f << uint64(RunAsGroup)).f_GetStrUniqueWritable());

				// User needs to be last command as other commands might rely on permissions that are lost when changing user
				if (RunAsUser != uid_t(-1))
					EnvList.f_Insert(Env.f_Insert("MalterlibLaunch_SetUid={}"_f << uint64(RunAsUser)).f_GetStrUniqueWritable());

				EnvList.f_Insert(Env.f_Insert("MalterlibLaunchEnd=true").f_GetStrUniqueWritable());
			}

			auto FinalEnv = fg_GetSys()->f_Environment();
			if (!mp_LastLaunchOptions.m_Environment.f_IsEmpty())
			{
				CSystemEnvironment NewEnvironment;
				if (mp_LastLaunchOptions.m_bMergeEnvironment)
				{
					auto OldEnv = fg_Move(FinalEnv);
					FinalEnv = mp_LastLaunchOptions.m_Environment;
					FinalEnv += OldEnv;
				}
				else
					FinalEnv = mp_LastLaunchOptions.m_Environment;
			}

			for (auto iEnv = FinalEnv.f_GetIterator(); iEnv; ++iEnv)
				EnvList.f_Insert(Env.f_Insert(NStr::CStr(NStr::CStr::CFormat("{}={}") << iEnv.f_GetKey() << *iEnv)).f_GetStrUniqueWritable());

			EnvList.f_Insert((ch8 *)nullptr);

			if (bShouldSpawn)
			{
				try
				{
					auto fCallPosixSpawnApi = [&](auto &&_fFunction, ch8 const *_pFunctionName, ch8 const *_pParams, auto && ...p_Params)
						{
							using namespace NStr;
							int ErrNo = _fFunction(p_Params...);
							if (ErrNo)
								DMibError(NMib::NPlatform::fg_FormatErrno("{}({}) in launch process"_f << _pFunctionName << _pParams, ErrNo));
						}
					;

#define DCallPosixSpawnApi(d_Function, d_Params, ...) fCallPosixSpawnApi(&d_Function, DMibStringize(d_Function), d_Params, __VA_ARGS__)

					posix_spawn_file_actions_t SpawnFileActions;
					DCallPosixSpawnApi(posix_spawn_file_actions_init, "", &SpawnFileActions);

					auto Cleanup = g_OnScopeExit / [&]
						{
							posix_spawn_file_actions_destroy(&SpawnFileActions);
						}
					;

					if (bCanSpawnChdir && !WorkingDirectory.f_IsEmpty())
					{
#ifdef DPlatformFamily_Linux
						fCallPosixSpawnApi
							(
								*NLocal::g_fPosixSpawnFileActionsAddchdirNP
								, "posix_spawn_file_actions_addchdir_np"
								, WorkingDirectory.f_GetStr()
								, &SpawnFileActions
								, WorkingDirectory.f_GetStr()
							)
						;
#elifdef DPlatformFamily_macOS
						if (__builtin_available(macOS 10.15, *))
							DCallPosixSpawnApi(posix_spawn_file_actions_addchdir_np, "", &SpawnFileActions, WorkingDirectory.f_GetStr());
#endif
					}

					posix_spawnattr_t SpawnAttributes;
					DCallPosixSpawnApi(posix_spawnattr_init, "", &SpawnAttributes);

					if (!bNeedsTwoPhaseSpawn && bCanSpawnGID && RunAsGroup != uid_t(-1))
					{
#ifdef DPlatformFamily_macOS
						if (__builtin_available(macOS 10.15, *))
							DCallPosixSpawnApi(posix_spawnattr_set_gid_np, "", &SpawnAttributes, RunAsGroup);
#endif
					}

					if (!bNeedsTwoPhaseSpawn && bCanSpawnUID && RunAsUser != uid_t(-1))
					{
#ifdef DPlatformFamily_macOS
						if (__builtin_available(macOS 10.15, *))
							DCallPosixSpawnApi(posix_spawnattr_set_uid_np, "", &SpawnAttributes, RunAsUser);
#endif
					}

					auto Cleanup2 = g_OnScopeExit / [&]
						{
							posix_spawnattr_destroy(&SpawnAttributes);
						}
					;

					auto fDestroyPipe = [&](int _Handle)
						{
							if (_Handle != -1)
								DCallPosixSpawnApi(posix_spawn_file_actions_addclose, "", &SpawnFileActions, _Handle);
						}
					;

					auto fCloseOrDup = [&](int _Handle, int _DestinationHandle)
						{
							if (_Handle == -1)
								DCallPosixSpawnApi(posix_spawn_file_actions_addclose, "", &SpawnFileActions, _DestinationHandle);
							else
								DCallPosixSpawnApi(posix_spawn_file_actions_adddup2, "", &SpawnFileActions, _Handle, _DestinationHandle);
						}
					;

					fCloseOrDup(_StdInRead, 0);

					fCloseOrDup(_StdOutWrite, 1);

					if (_StdErrWrite == -1)
						fCloseOrDup(_StdOutWrite, 2);
					else
						fCloseOrDup(_StdErrWrite, 2);

					fDestroyPipe(_StdInWrite);
					fDestroyPipe(_StdOutRead);
					fDestroyPipe(_StdErrRead);
					fDestroyPipe(_StdInRead);
					fDestroyPipe(_StdOutWrite);
					fDestroyPipe(_StdErrWrite);

					short PreviousFlags = 0;
					DCallPosixSpawnApi(posix_spawnattr_getflags, "", &SpawnAttributes, &PreviousFlags);
					short NewFlags = PreviousFlags;

					if (mp_LastLaunchOptions.m_bCreateNewProcessGroup)
					{
						DCallPosixSpawnApi(posix_spawnattr_setpgroup, "", &SpawnAttributes, 0);
						NewFlags |= POSIX_SPAWN_SETPGROUP;
					}

#ifdef DPlatformFamily_macOS
					if (mp_LastLaunchOptions.m_LaunchPriority != EExecutionPriority_Default)
					{
						if (&posix_spawnattr_set_qos_class_np)
						{
							int RelativePriority = 0;
							auto QosClass = NMib::NPlatform::fg_PriorityToQualityOfService(mp_LastLaunchOptions.m_LaunchPriority, RelativePriority);
							if (QosClass == QOS_CLASS_UTILITY || QosClass == QOS_CLASS_BACKGROUND)
								DCallPosixSpawnApi(posix_spawnattr_set_qos_class_np, "", &SpawnAttributes, QosClass);
						}
					}
#endif
					if (NewFlags != PreviousFlags)
						DCallPosixSpawnApi(posix_spawnattr_setflags, "", &SpawnAttributes, NewFlags);

#ifdef DPlatformFamily_macOS
					DCallPosixSpawnApi(NMib::NSys::fg_Mem_PrepareSpawnAttributes, "", &SpawnAttributes);
#endif

					auto pExecutable = ProgramToLaunch.f_GetStr();

					pid_t Pid = -1;
					{
#ifdef DPlatformFamily_macOS // We need to take the fork lock here as macOS doesn't support opening pipes with FD_CLOSEEXEC
						DMibLock(NMib::NPlatform::fg_ForkLock());
#endif
						DCallPosixSpawnApi(posix_spawn, pExecutable, &Pid, pExecutable, &SpawnFileActions, &SpawnAttributes, ParametersList.f_GetArray(), EnvList.f_GetArray());
					}

					{
						DMibLock(mp_PipeLock);
						mp_StdinWrite = _StdInWrite;
						mp_StdoutRead = _StdOutRead;
						mp_StderrRead = _StdErrRead;
						_StdInWrite = -1;
						_StdOutRead = -1;
						_StdErrRead = -1;
						fp_DestroyPipe(_StdInRead);
						fp_DestroyPipe(_StdOutWrite);
						fp_DestroyPipe(_StdErrWrite);
					}

					mp_ProcessID.f_Store(Pid);
				}
				catch (NException::CException const &_Exception)
				{
					_Errors += _Exception.f_GetErrorStr();
					_Errors += "\n";
					return false;
				}
			}
			else
			{
				// Until it calls execve the child runs with the signal handlers of this process, which can catch a signal for the launched process.
				// The child holds the write end of this close-on-exec pipe until it has called execve or exited, so its end tells when signals reach
				// the launched process. A child that another launch forks while the parent here still has the write end open inherits it and holds
				// it until that child has called execve, which can take as long as that child's start does, so the exec pipe lock keeps the forks of
				// other launches out until the parent has closed it. The child never releases the lock: it calls execve or exits. Launches that use
				// posix_spawn don't take the lock, since their children call execve at once.
				auto &ExecPipeLock = g_SubSystem_Process_Platform_POSIX_Launch->m_ExecPipeLock;
				ExecPipeLock.f_Lock();
				auto UnlockExecPipe = g_OnScopeExit / [&]
					{
						ExecPipeLock.f_Unlock();
					}
				;

				int ExecRead = -1;
				int ExecWrite = -1;
				if (!fg_CreatePipe(ExecRead, ExecWrite))
				{
					int ErrNo = errno;
					_Errors += NMib::NPlatform::fg_FormatErrno("pipe (launch process exec)", ErrNo);
					_Errors += "\n";
					return false;
				}

				auto DestroyExecPipe = g_OnScopeExit / [&]
					{
						fp_DestroyPipe(ExecRead);
						fp_DestroyPipe(ExecWrite);
					}
				;

#if !defined(DMibMemoryOverrideDll)
				if (fg_GetSys()->f_IsDll()) // We need to prepare
#endif
					NMib::NPlatform::fg_ForkPrepare();

				pid_t ForkResult = fork();

#if !defined(DMibMemoryOverrideDll)
				if (fg_GetSys()->f_IsDll()) // We need to cleanup after fork
#endif
					NMib::NPlatform::fg_ForkParentOrChild();

				if (ForkResult == -1)
				{
					int ErrNo = errno;
					_Errors += NMib::NPlatform::fg_FormatErrno("fork (launch process)", ErrNo);
					_Errors += "\n";
					return false;
				}
				else if (ForkResult == 0)
				{
					// 0 = stdin
					// 1 = stdout
					// 2 = stderr

					try
					{
						auto fCloseOrDup = [&](int _Handle, int _DestinationHandle)
							{
								if (_Handle == -1)
									close(_DestinationHandle);
								else
									dup2(_Handle, _DestinationHandle);
							}
						;

						fCloseOrDup(_StdInRead, 0);

						fCloseOrDup(_StdOutWrite, 1);

						if (_StdErrWrite == -1)
							fCloseOrDup(_StdOutWrite, 2);
						else
							fCloseOrDup(_StdErrWrite, 2);

						fp_DestroyPipe(_StdInWrite);
						fp_DestroyPipe(_StdOutRead);
						fp_DestroyPipe(_StdErrRead);
						fp_DestroyPipe(_StdInRead);
						fp_DestroyPipe(_StdOutWrite);
						fp_DestroyPipe(_StdErrWrite);

						if (mp_LastLaunchOptions.m_bCreateNewProcessGroup)
						{
							if (setpgid(0, 0))
							{
								int ErrNo = errno;
								DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno("setpgid(0, 0) when creating new process group in forked process", ErrNo));
								NMib::NSys::fg_TerminateProcess(65);
							}
						}

						if (mp_LastLaunchOptions.m_LaunchPriority != EExecutionPriority_Default)
							fg_Process_SetPriority(mp_LastLaunchOptions.m_LaunchPriority);

						for (auto iLimit = mp_LastLaunchOptions.m_Limits.f_GetIterator(); iLimit; ++iLimit)
						{
							NStr::CStr Error;
							int RLimit = fConvertProcessLimitToRLimit(iLimit.f_GetKey(), Error);

							if (Error)
							{
								DMibConErrOut("{}{\n}", Error);
								NMib::NSys::fg_TerminateProcess(67);
							}

							rlimit Limits;
							if (!getrlimit(RLimit, &Limits))
							{
								if (!iLimit->f_IsMaxUnchaned())
								{
									if (iLimit->f_IsMaxUnlimited())
										Limits.rlim_max = RLIM_INFINITY;
									else
										Limits.rlim_max = iLimit->m_MaxValue;
								}
								if (!iLimit->f_IsUnchaned())
								{
									if (iLimit->f_IsUnlimited())
										Limits.rlim_cur = RLIM_INFINITY;
									else
										Limits.rlim_cur = iLimit->m_Value;
								}
								if (setrlimit(RLimit, &Limits))
								{
									int ErrNo = errno;
									DMibConErrOut
										(
											"{}{\n}"
											, NMib::NPlatform::fg_FormatErrno
											(
												NStr::CStr::CFormat("setrlimit({}, {{{}, {}}) when setting limits in forked process") << RLimit << Limits.rlim_cur << Limits.rlim_max
												, ErrNo
											)
										)
									;
									NMib::NSys::fg_TerminateProcess(67);
								}
							}
							else
							{
								int ErrNo = errno;
								DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("getrlimit({}) when setting limits in forked process") << RLimit, ErrNo));
								NMib::NSys::fg_TerminateProcess(67);
							}
						}

						// Group needs to be set first as permissions to change group and user will be lost after setting user
						if (!bNeedsTwoPhaseSpawn && RunAsGroup != gid_t(-1))
						{
							if (setgid(RunAsGroup))
							{
								int ErrNo = errno;
								DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("setgid({}) when setting process group in forked process") << RunAsGroup, ErrNo));
								NMib::NSys::fg_TerminateProcess(65);
							}
						}

						if (!bNeedsTwoPhaseSpawn && RunAsUser != uid_t(-1))
						{
							if (setuid(RunAsUser))
							{
								int ErrNo = errno;
								DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("setuid({}) when setting process user in forked process") << RunAsUser, ErrNo));
								NMib::NSys::fg_TerminateProcess(64);
							}
						}

						if (!Chroot.f_IsEmpty())
						{
							if (!NMib::NFile::CFile::fs_FileExists(ChrootLaunchHelper, NMib::NFile::EFileAttrib_File))
							{
								DMibConErrOut("Could not find MalterlibSandBox_" DMibStringize(DArchitecture) " in program directory" DMibNewLine, 0);
								NMib::NSys::fg_TerminateProcess(1);
							}

							execve(ChrootLaunchHelper, ParametersList.f_GetArray(), EnvList.f_GetArray());
							int ErrNo = errno;
							DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("execve({}) when executing in forked chrooted process") << ProgramToLaunch, ErrNo));
							NMib::NSys::fg_TerminateProcess(1);
						}
						else
						{
							if (!WorkingDirectory.f_IsEmpty())
								NSys::NFile::fg_SetCurrentDirectory(WorkingDirectory);
						}

						execve(ProgramToLaunch.f_GetStr(), ParametersList.f_GetArray(), EnvList.f_GetArray());
						int ErrNo = errno;
						DMibConErrOut("{}{\n}", NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("execve({}) when executing in forked process") << ProgramToLaunch, ErrNo));
						NMib::NSys::fg_TerminateProcess(1);
					}
					catch (NException::CException const &_Exception)
					{
						DMibConErrOut("Error setting up for fork: {}{\n}", _Exception.f_GetErrorStr());
						NMib::NSys::fg_TerminateProcess(1);
					}
				}
				else
				{
					fp_DestroyPipe(ExecWrite);
					UnlockExecPipe();

					DMibLock(mp_PipeLock);
					mp_StdinWrite = _StdInWrite;
					mp_StdoutRead = _StdOutRead;
					mp_StderrRead = _StdErrRead;
					_StdInWrite = -1;
					_StdOutRead = -1;
					_StdErrRead = -1;
					fp_DestroyPipe(_StdInRead);
					fp_DestroyPipe(_StdOutWrite);
					fp_DestroyPipe(_StdErrWrite);

					// The group has to exist before the launch sends a group signal, which can come before the child has created it. The child creates
					// it as well and fails its start when that fails, so a failure here, such as EACCES once the child has called execve, needs no report.
					if (mp_LastLaunchOptions.m_bCreateNewProcessGroup)
						setpgid(ForkResult, ForkResult);

					mp_ProcessID.f_Store(ForkResult);

					// A close that terminates the process doesn't wait for a child that is held up before execve: SIGKILL can't be caught by the
					// signal handlers the child has until then. The close flags stay set and the wakeups read here are written again, so the launch
					// thread applies the close to the started process as well. The close flags of a launch that isn't threaded apply only once its
					// process has been reported, so only a call to f_Close interrupts the wait. A child that has called execve can have started descendants, which
					// its exit leaves out of the tree that the launch thread terminates, so the end of the exec pipe goes first, and a tree close
					// terminates the tree here as the launch thread does.
					bool bWokenUp = false;
					bool bKilled = false;
					while (true)
					{
						pollfd ToPoll[2] = {};
						int nPoll = 0;
						fg_AddReadPoll(ToPoll, nPoll, ExecRead);
						if (!bKilled)
							fg_AddReadPoll(ToPoll, nPoll, mp_WakeupPipeRead);

						if (poll(ToPoll, nPoll, -1) == -1)
						{
							int ErrNo = errno;
							if (ErrNo == EINTR)
								continue;

							_Errors += NMib::NPlatform::fg_FormatErrno("poll (launch process exec)", ErrNo);
							_Errors += "\n";
							break;
						}

						if (ToPoll[0].revents)
						{
							ch8 Byte;
							ssize_t ReadBytes = read(ExecRead, &Byte, 1);
							if (ReadBytes == 0)
								break;

							if (ReadBytes == -1)
							{
								int ErrNo = errno;
								if (ErrNo == EINTR)
									continue;

								_Errors += NMib::NPlatform::fg_FormatErrno("read (launch process exec)", ErrNo);
								_Errors += "\n";
								break;
							}
						}

						if (nPoll > 1 && ToPoll[1].revents)
						{
							fp_DrainWakeupPipe();
							bWokenUp = true;

							EProcessLaunchCloseFlag NeedTermination = EProcessLaunchCloseFlag_None;
							{
								DMibLock(mp_NeedTerminationLock);
								if (mp_bCloseRequested)
									NeedTermination = mp_NeedTermination;
							}

							if (NeedTermination & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree))
							{
								bKilled = true;
								if ((NeedTermination & EProcessLaunchCloseFlag_TerminateProcessTree) || mp_LastLaunchOptions.m_bSandboxed)
								{
									NStr::CStr TerminateErrors;
									if (!f_TerminateTree(TerminateErrors) || !TerminateErrors.f_IsEmpty())
									{
										_Errors += TerminateErrors;
										_Errors += "\n";
									}
								}
								else if (kill(ForkResult, SIGKILL) == -1)
								{
									int ErrNo = errno;
									_Errors += NMib::NPlatform::fg_FormatErrno("kill (launch process before exec)", ErrNo);
									_Errors += "\n";
								}
							}
						}
					}

					if (bWokenUp)
						fp_Wakeup();
				}
			}
			return true;
		}
		return false;
	}

	void CPOSIXLaunchContext::fp_Close()
	{
		DMibLock(mp_PipeLock);
		fp_DestroyPipe(mp_StdinWrite);
		fp_DestroyPipe(mp_StdoutRead);
		fp_DestroyPipe(mp_StderrRead);
	}

	bool CPOSIXLaunchContext::fp_DoStart(NStr::CStr &_Errors)
	{
		fp_Close();
		bool bOK = false;

		int StdoutRead; // parent stdout read int
		int StdoutWrite; // child stdout write int
		int StderrRead; // parent stdout read int
		int StderrWrite; // child stdout write int
		int StdinWrite; // parent stdin write int
		int StdinRead; // child stdin read int

		StdoutRead = -1;
		StdoutWrite = -1;
		StderrRead = -1;
		StderrWrite = -1;
		StdinWrite = -1;
		StdinRead = -1;

		do
		{
			// Create a child stdout pipe.
			if (mp_LastLaunchOptions.m_bEnableStdRedirection)
			{
				if (!fg_CreatePipe(StdoutRead, StdoutWrite))
				{
					int ErrNo = errno;
					_Errors += NMib::NPlatform::fg_FormatErrno("pipe (launch process stdout)", ErrNo);
					_Errors += "\n";
					break;
				}

				if (mp_LastLaunchOptions.m_bSeparateStdErr)
				{
					if (!fg_CreatePipe(StderrRead, StderrWrite))
					{
						int ErrNo = errno;
						_Errors += NMib::NPlatform::fg_FormatErrno("pipe (launch process stderr)", ErrNo);
						_Errors += "\n";
						break;
					}
				}

				// Create a child stdin pipe.
				if (!fg_CreatePipe(StdinRead, StdinWrite))
				{
					int ErrNo = errno;
					_Errors += NMib::NPlatform::fg_FormatErrno("pipe (launch process stdin)", ErrNo);
					_Errors += "\n";
					break;
				}
			}
			else
			{
				// We need this redirection for checking for process exit
				if (!fg_CreatePipe(StdoutRead, StdoutWrite))
				{
					int ErrNo = errno;
					_Errors += NMib::NPlatform::fg_FormatErrno("pipe (launch process check exit, stdout)", ErrNo);
					_Errors += "\n";
					break;
				}
			}

			if (StdoutRead != -1)
				fcntl(StdoutRead, F_SETFL, fcntl(StdoutRead, F_GETFL) | O_NONBLOCK);
			if (StderrRead != -1)
				fcntl(StderrRead, F_SETFL, fcntl(StderrRead, F_GETFL) | O_NONBLOCK);

			// launch the child process
			if (!fp_LaunchChild(StdoutRead, StdoutWrite, StdinRead, StdinWrite, StderrRead, StderrWrite, _Errors))
				break;

			// Child is launched. Close the parents copy of those pipe
			// ints that only the child should have open.
			// Make sure that no ints to the write end of the stdout pipe
			// are maintained in this process or else the pipe will not
			// close when the child process exits and ReadFile will hang.

			bOK = true;
		}
		while (0);

		fp_DestroyPipe(StdoutRead);
		fp_DestroyPipe(StdoutWrite);
		fp_DestroyPipe(StderrRead);

		fp_DestroyPipe(StderrWrite);
		fp_DestroyPipe(StdinWrite);
		fp_DestroyPipe(StdinRead);

		if (!bOK)
			fp_Close();

		return bOK;
	}

	void CPOSIXLaunchContext::fp_RedirectOutput(bool _bWaitForEOF)
	{
		// DMibScopeConOutTimeMeasure("fp_RedirectOutput");
		enum class EReadEnd
		{
			mc_NoOutput
			, mc_EndOfFile
			, mc_PausedOutput // The read output paused the output
			, mc_HeldOutput   // The output was paused, so the pipe was read only at its end
		};

		// The read that ends the output after a termination of the tree doesn't wait for the consumer: its limits bound it, and output already in
		// the pipes would otherwise be lost when the allowance of the termination went to a pipe that an escaped descendant keeps full
		bool bFinalRead = false;

		// _nReadLimit bounds the bytes read from the pipe, as a descendant that escaped the termination of the tree can keep a pipe full
		auto fRead = [&](int _FileDes, EProcessLaunchOutputType _OutputType, bool _bHoldOutput, umint _nReadLimit) -> EReadEnd
			{
				// A read of this pipe paused the output, also when it emptied the pipe
				bool bPausedOutput = false;
				bool bRead = false;
				bool bWasPaused = false;
				while (1)
				{
					bool bPaused = !bFinalRead && (fp_IsOutputPaused() || _bHoldOutput);
					if (bRead && bPaused && !bWasPaused)
						bPausedOutput = true;
					bWasPaused = bPaused;

					// The pause is checked first, so a read that used the rest of the limit and paused the output gives the other pipe the next turn
					if (_nReadLimit == 0)
						return bPausedOutput ? EReadEnd::mc_PausedOutput : EReadEnd::mc_NoOutput;

					// While the output is paused a pipe is read only at its end, which finds the end of the output of a process that exits without
					// writing more
					if (bPaused && !fsp_PipeHasEnded(_FileDes))
						return bPausedOutput ? EReadEnd::mc_PausedOutput : EReadEnd::mc_HeldOutput;

					{
						//DMibScopeConOutTimeMeasure("AllRead");
						uint8 Buffer[4096];

						ssize_t ReadBytes;
						ReadBytes = read(_FileDes, Buffer, fg_Min(umint(4096), _nReadLimit));

						if (ReadBytes == -1)
						{
							int ErrNo = errno;
							if (ErrNo == EAGAIN)
								return bPausedOutput ? EReadEnd::mc_PausedOutput : EReadEnd::mc_NoOutput;
							fp_OnOutput(EProcessLaunchOutputType_GeneralError, NMib::NPlatform::fg_FormatErrno("read (process launch redirect output)", ErrNo) + "\n");
							return bPausedOutput ? EReadEnd::mc_PausedOutput : EReadEnd::mc_NoOutput;
						}
						else if (ReadBytes == 0)
							return EReadEnd::mc_EndOfFile;

						bRead = true;
						_nReadLimit -= umint(ReadBytes);
						mp_nOutputBytesWithoutPausing -= fg_Min(mp_nOutputBytesWithoutPausing, umint(ReadBytes));

						if (mp_LastLaunchOptions.m_bEnableStdRedirection)
						{
							if (mp_LastLaunchOptions.m_fOnOutputBinary)
							{
								NContainer::CIOByteVector Output;
								Output.f_Insert(Buffer, ReadBytes);
								fp_OnOutputBinary(_OutputType, fg_Move(Output));
							}
							else
								fp_OnOutput(_OutputType, NStr::CStr(NStr::CAllowNUL(), (ch8 const *)Buffer, ReadBytes));
						}
					}
				}
			}
		;

		// A pipe is read until it is empty or the output pauses. The pipe whose output paused the output is read after the other one until the other
		// one pauses it, also across polls that find the output still paused, so a pipe that pauses the output each time it resumes doesn't keep the
		// other one from being read. When the first pipe stops at the pause, the second one is read only at its end, as the output can resume between
		// the two reads and would let the second pipe go first.
		auto fReadBoth = [&](auto &&_fReadStdOut, auto &&_fReadStdErr)
			{
				if (mp_bStdErrFirst)
				{
					EReadEnd ReadEnd = _fReadStdErr(false);
					if (ReadEnd == EReadEnd::mc_PausedOutput)
						mp_bStdErrFirst = false;
					_fReadStdOut(ReadEnd == EReadEnd::mc_PausedOutput || ReadEnd == EReadEnd::mc_HeldOutput);
				}
				else
				{
					EReadEnd ReadEnd = _fReadStdOut(false);
					if (ReadEnd == EReadEnd::mc_PausedOutput)
						mp_bStdErrFirst = true;
					_fReadStdErr(ReadEnd == EReadEnd::mc_PausedOutput || ReadEnd == EReadEnd::mc_HeldOutput);
				}
			}
		;

		if (_bWaitForEOF)
		{
			// The wakeup pipe, stdout and stderr
			pollfd ToPoll[3] = {};
			bool bStdOutEof = mp_StdoutRead == -1;
			bool bStdErrEof = mp_StderrRead == -1;
			while (!bStdOutEof || !bStdErrEof)
			{
				// Resuming the output and reading it without pausing write to the wakeup pipe. While the output is paused only the pipes that hold no
				// output are polled, for their end.
				bool bOutputPaused = fp_IsOutputPaused();
				int nPoll = 0;
				if (bOutputPaused)
					fg_AddReadPoll(ToPoll, nPoll, mp_WakeupPipeRead);
				if (!bStdOutEof && !(bOutputPaused && fsp_PipeHasOutput(mp_StdoutRead)))
					fg_AddReadPoll(ToPoll, nPoll, mp_StdoutRead);
				if (!bStdErrEof && !(bOutputPaused && fsp_PipeHasOutput(mp_StderrRead)))
					fg_AddReadPoll(ToPoll, nPoll, mp_StderrRead);

				int PollReturn = poll(ToPoll, nPoll, 1000);
				if (PollReturn == -1)
				{
					int ErrNo = errno;
					if (ErrNo != EINTR)
					{
						fp_OnOutput(EProcessLaunchOutputType_GeneralError, NMib::NPlatform::fg_FormatErrno(NStr::CFStr256::CFormat("poll ({}, launch process)") << nPoll, ErrNo) + "\n");
						break;
					}
				}

				if (bOutputPaused)
					fp_DrainWakeupPipe();

				// The process has exited, so the output is held open by descendants, which a tree termination ends
				bool bTerminateTree = false;
				bool bOutputEnds = false;
				{
					DMibLock(mp_NeedTerminationLock);
					if (mp_NeedTermination & EProcessLaunchCloseFlag_TerminateProcessTree)
					{
						mp_NeedTermination = mp_NeedTermination & ~EProcessLaunchCloseFlag_TerminateProcessTree;
						bTerminateTree = true;
					}
					bOutputEnds = mp_bOutputEndsAtTermination;
				}

				// The output ends at the termination only once the process itself is gone. A termination that fails to kill it, as for an elevated
				// launch on macOS without a process ID or one that this process may not signal, leaves it running, so the output goes on to its end.
				if (bTerminateTree)
				{
					NStr::CStr Errors;
					bool bTerminated = f_TerminateTree(Errors);
					if (bTerminated)
						bOutputEnds = true;
					if (!bTerminated || !Errors.f_IsEmpty())
						fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, Errors);
				}

				// The output ends with what the pipes hold after the termination of the tree, and a write that the termination cut short adds at most
				// the free space of its pipe. Before that, a round reads at most a mebibyte from each pipe, so a descendant that keeps a pipe full
				// can't keep the launch from seeing a termination of the tree.
				umint nStdOutReadLimit = 1024 * 1024;
				umint nStdErrReadLimit = 1024 * 1024;
				if (bOutputEnds)
				{
					nStdOutReadLimit = fsp_PipeOutputBytes(mp_StdoutRead) + 64 * 1024;
					nStdErrReadLimit = fsp_PipeOutputBytes(mp_StderrRead) + 64 * 1024;
				}
				bFinalRead = bOutputEnds;

				fReadBoth
					(
						[&](bool _bHoldOutput)
						{
							if (bStdOutEof)
								return EReadEnd::mc_NoOutput;

							auto ReadEnd = fRead(mp_StdoutRead, EProcessLaunchOutputType_StdOut, _bHoldOutput, nStdOutReadLimit);
							if (ReadEnd == EReadEnd::mc_EndOfFile)
								bStdOutEof = true;
							return ReadEnd;
						}
						, [&](bool _bHoldOutput)
						{
							if (bStdErrEof)
								return EReadEnd::mc_NoOutput;

							auto ReadEnd = fRead(mp_StderrRead, EProcessLaunchOutputType_StdErr, _bHoldOutput, nStdErrReadLimit);
							if (ReadEnd == EReadEnd::mc_EndOfFile)
								bStdErrEof = true;
							return ReadEnd;
						}
					)
				;

				// A descendant that left the process group, and so escaped the termination of the tree, can hold the output open for as long as
				// it runs. The killed processes can't write more, so the output ends with what the pipes held after the termination.
				if (bOutputEnds)
					break;
			}

			// A close that asked to terminate the tree before the process was reaped left the termination to this thread, also when the output
			// had already ended. A close after the reap terminates the tree itself.
			bool bTerminateTree = false;
			{
				DMibLock(mp_NeedTerminationLock);
				if (mp_NeedTermination & EProcessLaunchCloseFlag_TerminateProcessTree)
				{
					mp_NeedTermination = mp_NeedTermination & ~EProcessLaunchCloseFlag_TerminateProcessTree;
					bTerminateTree = true;
				}
			}

			if (bTerminateTree)
			{
				NStr::CStr Errors;
				if (!f_TerminateTree(Errors))
					fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, Errors);
			}
		}
		else
		{
			// A round of the launch loop reads at most a mebibyte from each pipe, so a process that keeps a pipe readable can't keep the loop from
			// reaping it or handling a close
			fReadBoth
				(
					[&](bool _bHoldOutput)
					{
						if (mp_StdoutRead == -1)
							return EReadEnd::mc_NoOutput;

						auto ReadEnd = fRead(mp_StdoutRead, EProcessLaunchOutputType_StdOut, _bHoldOutput, 1024 * 1024);
						if (ReadEnd == EReadEnd::mc_EndOfFile)
							fp_DestroyPipe(mp_StdoutRead);
						return ReadEnd;
					}
					, [&](bool _bHoldOutput)
					{
						if (mp_StderrRead == -1)
							return EReadEnd::mc_NoOutput;

						auto ReadEnd = fRead(mp_StderrRead, EProcessLaunchOutputType_StdErr, _bHoldOutput, 1024 * 1024);
						if (ReadEnd == EReadEnd::mc_EndOfFile)
							fp_DestroyPipe(mp_StderrRead);
						return ReadEnd;
					}
				)
			;
		}
	}

	bool fg_TerminateProcess(pid_t _ProcessID, NStr::CStr &_Errors)
	{
		if (kill(_ProcessID, SIGKILL))
		{
			int ErrNo = errno;
			_Errors += NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("kill({}) when terminating launched process") << _ProcessID, ErrNo);
			return false;
		}
		return true;
	}

	bool fg_StopProcess(pid_t _ProcessID, NStr::CStr &_Errors)
	{
		if (kill(_ProcessID, SIGTERM))
		{
			int ErrNo = errno;
			_Errors += NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("kill({}) when stopping launch process") << _ProcessID, ErrNo);
			return false;
		}
		return true;
	}

	bool fg_TerminateProcessTree(pid_t _ProcessID, NStr::CStr &_Errors)
	{
#ifdef DPlatformFamily_macOS
		return fg_MacOS_Process_TerminateTree(_ProcessID, _Errors);
#elif defined(DPlatformFamily_Linux)
		return fg_Linux_Process_TerminateTree(_ProcessID, _Errors);
#else
		_Errors += "Kill process tree not implemented for this platform";
		return false;
#endif
	}

	// The tree is found through the parents of the processes, which misses processes whose parent has exited. Those stay in
	// the process group of a launch that made one, which is all that is left to terminate once the process has been reaped. The reap lock is held
	// throughout, as the ID of a reaped process can be given to another process, and the tree is found from the process.
	bool CPOSIXLaunchContext::f_TerminateTree(NStr::CStr &o_Errors)
	{
		pid_t ProcessID = mp_ProcessID.f_Load();
		if (ProcessID <= 0)
		{
			o_Errors += "No process ID to terminate the tree of";
			return false;
		}

		DMibLock(mp_ReapLock);
		bool bReaped = mp_bReaped.f_Load();
		bool bTerminated = bReaped || fg_TerminateProcessTree(ProcessID, o_Errors);

		if (mp_LastLaunchOptions.m_bCreateNewProcessGroup)
		{
			// The ID of a process group with members is not given to new processes. So once the process has been reaped, a
			// process with its ID means that the group is gone and the ID can be that of another group
			if (bReaped && (kill(ProcessID, 0) == 0 || errno == EPERM))
				return bTerminated;

			// The group is led by the launched process, which this process can signal, so a kill of the group that succeeds kills it too
			if (kill(-ProcessID, SIGKILL) == 0)
				return true;

			int ErrNo = errno;
			if (ErrNo != ESRCH)
				o_Errors += NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("kill({}) when terminating launch process group") << (-ProcessID), ErrNo);
		}

		return bTerminated;
	}

	// A threaded launch gets its process after it has been started, so a signal before that waits for the process
	bool CPOSIXLaunchContext::f_Signal(int _Signal, bool _bGroup, NStr::CStr &o_Errors)
	{
		DMibLock(mp_ReapLock);
		if (!mp_bProcessIDPublished)
		{
			mp_PendingSignals.f_Insert(CPendingSignal{.m_Signal = _Signal, .m_bGroup = _bGroup});
			return true;
		}

		return fp_SignalLocked(_Signal, _bGroup, o_Errors);
	}

	// A reaped process has exited, which the launch reports once it has read the output, and its ID can be given to another process, so it is not
	// signaled. Its group is, while the group has members: the ID of a group with members is not given to new processes, so once the process has
	// been reaped, a process with its ID or no group with it means that the group is gone. A launch without a process ID signals nothing, as kill
	// with an ID of 0 or -1 signals other processes. One that failed has no process to signal, while one that started without an ID, as an
	// elevated launch on macOS that doesn't output the ID, has a process that the signal can't reach, so the signal fails.
	bool CPOSIXLaunchContext::fp_SignalLocked(int _Signal, bool _bGroup, NStr::CStr &o_Errors)
	{
		pid_t ProcessID = mp_ProcessID.f_Load();
		if (ProcessID <= 0)
		{
			if (!mp_bLaunchedProcess)
				return true;

			o_Errors += "The launched process has no process ID to signal";
			return false;
		}

		bool bReaped = mp_bReaped.f_Load();
		if (bReaped && (!_bGroup || kill(ProcessID, 0) == 0 || errno == EPERM))
			return true;

		pid_t SignalID = _bGroup ? -ProcessID : ProcessID;
		if (kill(SignalID, _Signal) == 0)
			return true;

		int ErrNo = errno;
		if (bReaped && ErrNo == ESRCH)
			return true;

		o_Errors += NMib::NPlatform::fg_FormatErrno(NStr::CStr::CFormat("kill({}, {}) when signaling launched process") << SignalID << _Signal, ErrNo);
		return false;
	}

	// Runs once the launch has its process, or knows that it has none, and returns the errors of the signals for the launch to report
	NStr::CStr CPOSIXLaunchContext::fp_SendPendingSignals(bool _bStarted)
	{
		NStr::CStr Errors;
		DMibLock(mp_ReapLock);
		mp_bProcessIDPublished = true;
		mp_bLaunchedProcess = _bStarted;
		for (auto &Pending : mp_PendingSignals)
		{
			NStr::CStr Error;
			if (!fp_SignalLocked(Pending.m_Signal, Pending.m_bGroup, Error))
				Errors += Error + "\n";
		}
		mp_PendingSignals.f_Clear();

		return Errors;
	}

	aint CPOSIXLaunchContext::f_Main()
	{
		NStr::CStr Errors;
		bool bStarted = fp_DoStart(Errors);

		// A launched callback can stop the process and wait for the process to handle the stop, so the stop has to reach the process at once
		NStr::CStr SignalErrors = fp_SendPendingSignals(bStarted);

		fp_OnLaunched(Errors, bStarted ? (void *)(umint)mp_ProcessID.f_Load() : nullptr, bStarted);

		// A start that succeeded reports its errors, such as one waiting for the forked child to exec, as output
		if (bStarted && !Errors.f_IsEmpty())
			fp_OnOutput(EProcessLaunchOutputType_GeneralError, Errors);

		if (!SignalErrors.f_IsEmpty())
			fp_OnOutput(EProcessLaunchOutputType_GeneralError, SignalErrors);

		if (!bStarted)
			return 0;

		if (mp_pUnhandledOutput)
		{
			mp_pUnhandledOutput->f_SetOnResume
				(
					[this]
					{
						fp_Wakeup();
					}
				)
			;
		}

		// The consumer can finish handling output after the launch thread is done, which can be after the launch context is gone
		auto ClearOnResume = g_OnScopeExit / [&]
			{
				if (mp_pUnhandledOutput)
					mp_pUnhandledOutput->f_SetOnResume({});
			}
		;

		bool bExited = false;

		int ExitCode = 255;

		if (mp_ProcessID.f_Load() == -1)
			bExited = true;
		else
		{
			if (mp_LastLaunchOptions.m_CPUUsage != 0.0 && mp_LastLaunchOptions.m_CPUUsage != 1.0)
				mp_pCPULimiter = fg_GetCPULimiter(mp_LastLaunchOptions.m_ProcessGroup, mp_LastLaunchOptions.m_CPUUsage, mp_ProcessID.f_Load());

#ifdef DPlatformFamily_macOS
			proc_taskallinfo TaskInfoAll = {0};
#endif

			// Make sure we are non-blocking
			if (mp_StdoutRead != -1)
				fcntl(mp_StdoutRead, F_SETFL, fcntl(mp_StdoutRead, F_GETFL) | O_NONBLOCK);
			if (mp_StderrRead != -1)
				fcntl(mp_StderrRead, F_SETFL, fcntl(mp_StderrRead, F_GETFL) | O_NONBLOCK);

			// The wakeup pipe, stdout and stderr
			pollfd ToPoll[3] = {};

			// A descendant that escaped the termination of the tree can hold the pipes open without writing, and the exit of the process
			// doesn't wake the poll, so once the tree is terminated the poll has a timeout and the process is reaped
			bool bTreeTerminated = false;

			while (true)
			{
				// Resuming the output and reading it without pausing write to the wakeup pipe. While the output is paused only the pipes that hold no
				// output are polled, for their end, and the poll has a timeout, as the end of a pipe that holds output doesn't wake it, so a process
				// that exits is reaped also when it left output. Its exit is reported once that output is read.
				bool bOutputPaused = fp_IsOutputPaused();
				int nPoll = 0;
				int iWakeupPoll = nPoll;
				fg_AddReadPoll(ToPoll, nPoll, mp_WakeupPipeRead);
				if (mp_StdoutRead != -1 && !(bOutputPaused && fsp_PipeHasOutput(mp_StdoutRead)))
					fg_AddReadPoll(ToPoll, nPoll, mp_StdoutRead);
				if (mp_StderrRead != -1 && !(bOutputPaused && fsp_PipeHasOutput(mp_StderrRead)))
					fg_AddReadPoll(ToPoll, nPoll, mp_StderrRead);

				int PollReturn;
				if (mp_StdoutRead == -1 && mp_StderrRead == -1)
					PollReturn = poll(ToPoll, nPoll, 1); // In this case we have no way to get a notification when process exits
				else
				{
					PollReturn = poll
						(
							ToPoll
							, nPoll
							, (bOutputPaused || bTreeTerminated) ? int((fg_Max(mp_LastLaunchOptions.m_PausedOutputExitCheckInterval, fp64(0.001)) * fp64(1000.0)).f_ToIntRound()) : -1
						)
					;
				}

				if (PollReturn == -1)
				{
					int ErrNo = errno;
					if (ErrNo != EINTR)
					{
						fp_OnOutput(EProcessLaunchOutputType_GeneralError, NMib::NPlatform::fg_FormatErrno(NStr::CFStr256::CFormat("poll ({}, launch process)") << nPoll, ErrNo) + "\n");
						bExited = true;
						break;
					}
				}

				fp_RedirectOutput(false);

				if (mp_bStdInErrorsPending.f_Load())
					fp_ReportStdInErrors(false);

				// You have to get proc info before wait4 as the zombie process will be invalid after it
#ifdef DPlatformFamily_macOS
				bool bTaskInfoValid = true;
				int ResultBytes = proc_pidinfo(mp_ProcessID.f_Load(), PROC_PIDTASKINFO, 0, &TaskInfoAll.ptinfo, PROC_PIDTASKINFO_SIZE);
				if (ResultBytes < PROC_PIDTASKINFO_SIZE)
					bTaskInfoValid = false;

				bool bAskForZombie = true;

				if (NMib::CSystem::ms_PlatformVersion >= 10'05'00 && NMib::CSystem::ms_PlatformVersion < 10'06'00)
					bAskForZombie = false; // On macOS 10.5 asking for a zombie process will cause a kernel panic

				ResultBytes = proc_pidinfo(mp_ProcessID.f_Load(), PROC_PIDTBSDINFO, bAskForZombie, &TaskInfoAll.pbsd, PROC_PIDTBSDINFO_SIZE);

				if (ResultBytes < PROC_PIDTBSDINFO_SIZE)
					bTaskInfoValid = false;
#endif

				rusage RUsage;
				int Status = 0;
				int WaitResult;
				int WaitErrNo;
				{
					DMibLock(mp_ReapLock);
					WaitResult = wait4(mp_ProcessID.f_Load(), &Status, WNOHANG, &RUsage);
					WaitErrNo = errno;
					if (WaitResult > 0)
						mp_bReaped.f_Store(1);
				}

				// Stdin belongs to the launched process: once it has exited, writes can only reach descendants that outlive it, which the launch
				// doesn't serve, so they are cancelled before any callback for the exit, also while the output drains. Such a descendant can keep
				// stdin open without reading it, which would keep a write waiting for room in the pipe and holding the pipe lock that a close of
				// stdin or of the launch from those callbacks needs.
				if (WaitResult > 0)
					fp_CancelStdInWrites();

				if (WaitResult == -1)
				{
					bExited = true;
					fp_OnOutput(EProcessLaunchOutputType_GeneralError, NMib::NPlatform::fg_FormatErrno("waitpid (launch process)", WaitErrNo) + "\n");
					break;
				}

				if (WaitResult != 0)
				{
					fp_UpdateOverallStats
						(
							RUsage
#ifdef DPlatformFamily_macOS
							, bTaskInfoValid ? &TaskInfoAll : nullptr
#endif
						)
					;

					if (WIFEXITED(Status))
					{
						ExitCode = WEXITSTATUS(Status);
						bExited = true;
						break;
					}
					else if (WIFSIGNALED(Status))
					{
						int Signal = WTERMSIG(Status);
						bool bCoreDumped = WCOREDUMP(Status);
						bExited = true;
						fp_OnOutput
							(
								EProcessLaunchOutputType_GeneralError
								, NStr::CStr::CFormat("Process terminated due to signal {}{}\n") << Signal << (bCoreDumped ? " and a core dump was created" : "")
							)
						;
						break;
					}
					else if (WIFSTOPPED(Status))
					{
						int Signal = WSTOPSIG(Status);
						bExited = true;
						fp_OnOutput(EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("Process stopped due to signal {}\n") << Signal);
						break;
					}
					else
					{
						bExited = true;
						fp_OnOutput(EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("Unknown exit reason {}\n") << Status);
						break;
					}
				}

				if (ToPoll[iWakeupPoll].revents & POLLRDNORM)
				{
					fp_DrainWakeupPipe();

					EProcessLaunchCloseFlag NeedTermination = EProcessLaunchCloseFlag_None;
					bool bNeedWait = false;
					bool bClosed = false;
					{
						DMibLock(mp_NeedTerminationLock);
						NeedTermination = mp_NeedTermination;
						bNeedWait = mp_bNeedWait;
						bClosed = mp_bClosed;
						if (mp_bOutputEndsAtTermination)
							bTreeTerminated = true;

						// The output that resumes also wakes the launch while the stopped process exits, which a second SIGTERM could cut short
						if (bClosed)
							mp_NeedTermination = mp_NeedTermination & ~EProcessLaunchCloseFlag_StopProcess;
					}

					// This thread reaps the process and leaves the loop once it has, so the process has not been reaped here
					if (bClosed)
					{
						if (NeedTermination & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree))
						{
							NStr::CStr TempRet;
							if (mp_ProcessID.f_Load())
							{
								if ((NeedTermination & EProcessLaunchCloseFlag_TerminateProcessTree) || mp_LastLaunchOptions.m_bSandboxed)
								{
									bTreeTerminated = true;

									// A sandboxed launch terminates its tree also for a close that asks to terminate only the process, so the output
									// ends as after any termination of the tree. A termination that can't kill the process, as an elevated one that
									// this process may not signal, reports why and keeps the wait that the close asked for, so the launch still reaps
									// the process and reports its exit.
									if (f_TerminateTree(TempRet))
									{
										DMibLock(mp_NeedTerminationLock);
										mp_bOutputEndsAtTermination = true;
									}
								}
								else
								{
									if (!fg_TerminateProcess(mp_ProcessID.f_Load(), TempRet))
										bNeedWait = false;
								}
							}
							else
							{
								fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, "Cannot terminate process, because no process ID is available");
								bNeedWait = false;
							}
							if (!TempRet.f_IsEmpty())
								fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, TempRet);
						}
						else if (NeedTermination & EProcessLaunchCloseFlag_StopProcess)
						{
							NStr::CStr TempRet;
							if (mp_ProcessID.f_Load())
							{
								if (!fg_StopProcess(mp_ProcessID.f_Load(), TempRet))
									bNeedWait = false;
							}
							else
							{
								fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, "Cannot stop process, because no process ID is available");
								bNeedWait = false;
							}
							if (!TempRet.f_IsEmpty())
								fp_OnOutput(EProcessLaunchOutputType_TerminateMessage, TempRet);
						}
						if (!bNeedWait)
							break;
					}
				}
			}
			mp_pCPULimiter.f_Clear();
		}

		/*
				if (mp_StdoutRead != -1)
			fcntl(mp_StdoutRead, F_SETFL, 0);
		if (mp_StderrRead != -1)
			fcntl(mp_StderrRead, F_SETFL, 0);*/
		// A reaped process had its stdin writes cancelled when it was reaped. Without a reaped process, as for an elevated launch on macOS that
		// has no process ID, the end of the output is the only sign that the process exited, so stdin stays writable until the final read has
		// reached it.
		fp_RedirectOutput(bExited);
		fp_CancelStdInWrites();
		fp_ReportStdInErrors(true);

		if (bExited)
		{
			if (mp_LastLaunchOptions.m_fOnStateChange)
				fp_OnExit(ExitCode);
		}

		fp_Close();
		return 0;
	}

	// Only runs on the launch thread
	bool CPOSIXLaunchContext::fp_IsOutputPaused()
	{
		bool bPaused = fp_ShouldPauseOutput();
		if (bPaused && !mp_bOutputPaused && mp_LastLaunchOptions.m_fOnOutputPaused)
			mp_LastLaunchOptions.m_fOnOutputPaused();

		mp_bOutputPaused = bPaused;
		return bPaused;
	}

	// A closed launch reads its output without waiting for the consumer, which can be the thread that closes it and wait for the launch. Only runs
	// on the launch thread.
	bool CPOSIXLaunchContext::fp_ShouldPauseOutput()
	{
		if (!mp_pUnhandledOutput || !mp_pUnhandledOutput->f_IsPaused())
			return false;

		{
			DMibLock(mp_NeedTerminationLock);
			if (mp_bClosed || mp_bOutputWithoutPausing)
				return false;

			// A write that the termination cut short adds at most the free space of its pipe
			if (fg_Exchange(mp_bTreeTerminated, false))
				mp_nOutputBytesWithoutPausing = fsp_PipeOutputBytes(mp_StdoutRead) + fsp_PipeOutputBytes(mp_StderrRead) + 2 * 64 * 1024;
		}

		return mp_nOutputBytesWithoutPausing == 0;
	}

	umint CPOSIXLaunchContext::fsp_PipeOutputBytes(int _FileDes)
	{
		int nBytes = 0;
		if (_FileDes == -1 || ioctl(_FileDes, FIONREAD, &nBytes) == -1 || nBytes < 0)
			return 0;

		return umint(nBytes);
	}

	// A pipe that can't be checked is treated as holding output, which is read once the output resumes
	bool CPOSIXLaunchContext::fsp_PipeHasOutput(int _FileDes)
	{
		int nBytes = 0;
		if (ioctl(_FileDes, FIONREAD, &nBytes) == -1)
			return true;

		return nBytes > 0;
	}

	// A pipe that is ready to read but holds no output is at its end or has failed, so a read of it can't take output that arrives after the check.
	// The check of the output comes after the poll, as the launch thread is the only reader of the pipe and output that made it ready is still in it.
	bool CPOSIXLaunchContext::fsp_PipeHasEnded(int _FileDes)
	{
		pollfd ToPoll = {};
		ToPoll.fd = _FileDes;
		ToPoll.events = POLLRDNORM;
		if (poll(&ToPoll, 1, 0) != 1)
			return false;

		return !fsp_PipeHasOutput(_FileDes);
	}

	// Whoever terminated the tree waits for its exit, which is reported after its output, so the output that the tree left in the pipes is read
	// without waiting for the consumer. The termination misses descendants whose parent exited when the launch has no process group of its own, so
	// what they write after that waits for the consumer.
	void CPOSIXLaunchContext::f_ReadTerminatedTreeOutput()
	{
		DMibLock(mp_NeedTerminationLock);
		mp_bTreeTerminated = true;
		mp_bOutputEndsAtTermination = true;
		fp_Wakeup();
	}

	// The wakeup pipe doesn't block its writers: a full pipe already holds a wakeup that the launch thread hasn't read.
	void CPOSIXLaunchContext::fp_Wakeup()
	{
		ch8 Wakeup = 0;
		while (write(mp_WakeupPipeWrite, &Wakeup, sizeof(Wakeup)) == -1 && errno == EINTR)
			;
	}

	void CPOSIXLaunchContext::fp_DrainWakeupPipe()
	{
		while (true)
		{
			uint8 Buffer[16];
			ssize_t ReadBytes = read(mp_WakeupPipeRead, Buffer, 16);
			if (ReadBytes <= 0)
				break;
		}
	}

	void CPOSIXLaunchContext::fp_OnLaunched(NMib::NStr::CStr const &_Error, void *_pProcess, bool _bSuccess)
	{
		fp64 TimeSinceStart;
		{
			DMibLock(mp_ExitTimeLock);
			TimeSinceStart = mp_TimeSinceStart.f_GetTime();
			if (!_pProcess)
				mp_ExitTime = TimeSinceStart;
		}
		// if (mp_LastLaunchOptions.m_bAllowLaunchedInForeground && _pProcess)
		// 	AllowSetForegroundWindow(GetProcessId(_pProcess));
		if (mp_LastLaunchOptions.m_fOnStateChange)
		{
			if (mp_LastLaunchOptions.m_fDispatcher)
			{
				NStorage::TCSharedPointer<CPOSIXLaunchContext> pThis = fg_Explicit(this);
				mp_LastLaunchOptions.m_fDispatcher
					(
						[_Error, _pProcess, pThis, TimeSinceStart, _bSuccess]()
						{
							if (_bSuccess)
								pThis->mp_LastLaunchOptions.m_fOnStateChange(_pProcess, TimeSinceStart);
							else
								pThis->mp_LastLaunchOptions.m_fOnStateChange(_Error, TimeSinceStart);
						}
					)
				;
			}
			else
			{
				if (_bSuccess)
					mp_LastLaunchOptions.m_fOnStateChange(_pProcess, TimeSinceStart);
				else
					mp_LastLaunchOptions.m_fOnStateChange(_Error, TimeSinceStart);
			}
		}
	}

	void CPOSIXLaunchContext::fp_OnOutput(EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
	{
		if (mp_LastLaunchOptions.m_fOnOutput)
		{
			if (mp_LastLaunchOptions.m_fDispatcher)
			{
				NStorage::TCSharedPointer<CPOSIXLaunchContext> pThis = fg_Explicit(this);
				mp_LastLaunchOptions.m_fDispatcher
					(
						[_OutputType, _Output, pThis, pUnhandled = fp_CountUnhandled(_Output.f_GetLen())]()
						{
							auto Handled = g_OnScopeExit / [&]
								{
									pUnhandled->f_Handled();
								}
							;
							pThis->mp_LastLaunchOptions.m_fOnOutput(_OutputType, _Output);
						}
					)
				;
			}
			else
				mp_LastLaunchOptions.m_fOnOutput(_OutputType, _Output);
		}
	}

	void CPOSIXLaunchContext::fp_OnOutputBinary(EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector &&_Output)
	{
		if (mp_LastLaunchOptions.m_fDispatcher)
		{
			auto pUnhandled = fp_CountUnhandled(_Output.f_GetLen());
			NStorage::TCSharedPointer<CPOSIXLaunchContext> pThis = fg_Explicit(this);
			mp_LastLaunchOptions.m_fDispatcher
				(
					[_OutputType, Output = fg_Move(_Output), pThis, pUnhandled]()
					{
						auto Handled = g_OnScopeExit / [&]
							{
								pUnhandled->f_Handled();
							}
						;
						pThis->mp_LastLaunchOptions.m_fOnOutputBinary(_OutputType, Output);
					}
				)
			;
		}
		else
			mp_LastLaunchOptions.m_fOnOutputBinary(_OutputType, _Output);
	}

	void CPOSIXLaunchContext::fp_OnExit(uint32 _ExitCode)
	{
		fp64 TimeSinceStart;
		{
			DMibLock(mp_ExitTimeLock);
			TimeSinceStart = mp_TimeSinceStart.f_GetTime();
			mp_ExitTime = TimeSinceStart;
		}

		if (mp_LastLaunchOptions.m_fOnStateChange)
		{
			if (mp_LastLaunchOptions.m_fDispatcher)
			{
				NStorage::TCSharedPointer<CPOSIXLaunchContext> pThis = fg_Explicit(this);
				mp_LastLaunchOptions.m_fDispatcher
					(
						[pThis, _ExitCode, TimeSinceStart]()
						{
							pThis->mp_LastLaunchOptions.m_fOnStateChange(_ExitCode, TimeSinceStart);
						}
					)
				;
			}
			else
				mp_LastLaunchOptions.m_fOnStateChange(_ExitCode, TimeSinceStart);
		}
	}

	bool CPOSIXLaunchContext::f_Open(CProcessLaunchParams const &_Options, NStorage::TCSharedPointer<NPrivate::CUnhandledOutput> &&_pUnhandledOutput)
	{
		mp_LastLaunchOptions = _Options;
		mp_bSandboxed = _Options.m_bSandboxed;
		mp_pUnhandledOutput = fg_Move(_pUnhandledOutput);
		return true;
	}

	// A launch with a dispatcher always counts its output
	auto CPOSIXLaunchContext::fp_CountUnhandled(umint _nBytes) -> NStorage::TCSharedPointer<NPrivate::CUnhandledOutput::CBytes>
	{
		return fg_Construct(mp_pUnhandledOutput, _nBytes);
	}

	bool CPOSIXLaunchContext::f_Start(EProcessLaunchCloseFlag _Flags)
	{
		if (mp_bStarted)
			DMibError(NStr::CStrNonTracked("Launch has already been started"));
		mp_bStarted = true;
		// Increase ref count for thread

		if (!fg_CreatePipe(mp_WakeupPipeRead, mp_WakeupPipeWrite))
			DMibError(NStr::CStrNonTracked(NMib::NPlatform::fg_FormatErrno("pipe (process launch wakeup)", errno)));

		fcntl(mp_WakeupPipeRead, F_SETFL, fcntl(mp_WakeupPipeRead, F_GETFL) | O_NONBLOCK);
		fcntl(mp_WakeupPipeWrite, F_SETFL, fcntl(mp_WakeupPipeWrite, F_GETFL) | O_NONBLOCK);

		if (!fg_CreatePipe(mp_StdInCancelPipeRead, mp_StdInCancelPipeWrite))
			DMibError(NStr::CStrNonTracked(NMib::NPlatform::fg_FormatErrno("pipe (process launch stdin cancel)", errno)));

		fcntl(mp_StdInCancelPipeWrite, F_SETFL, fcntl(mp_StdInCancelPipeWrite, F_GETFL) | O_NONBLOCK);

		if (mp_LastLaunchOptions.m_bThreaded)
		{
			m_RefCount.f_Increase(DIfRefCountDebugging(m_DebugSelfThreadRef));
			auto CleanupRef = fg_OnScopeExit
				(
					[&]() mutable
					{
						m_RefCount.f_Decrease(DIfRefCountDebugging(m_DebugSelfThreadRef));
					}
				)
			;

			this->f_Start(EExecutionPriority_High, 0, 0, EThreadCreateFlag_AutoDestroy);

			CleanupRef.f_Clear();
		}
		else
		{
			{
				DMibLock(mp_NeedTerminationLock);
				mp_NeedTermination = fp_CloseTermination(_Flags);
				if (_Flags & (EProcessLaunchCloseFlag_LingerUntilDone | EProcessLaunchCloseFlag_BlockOnExit))
					mp_bNeedWait = true;
				// The starting thread runs the launch until the exit and can be the consumer of its output, so the launch reads like a closed one,
				// without waiting for the consumer
				mp_bClosed = true;
			}
			fp_Wakeup();
			f_Main();
		}
		return true;
	}

	// A sandboxed launch terminates its tree also for a close that asks to terminate only the process, also when the launch has already reaped
	// the process and only waits for the output that descendants hold open.
	EProcessLaunchCloseFlag CPOSIXLaunchContext::fp_CloseTermination(EProcessLaunchCloseFlag _Flags) const
	{
		auto NeedTermination = _Flags & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_StopProcess);
		if (mp_bSandboxed && (NeedTermination & EProcessLaunchCloseFlag_TerminateProcess))
			NeedTermination = NeedTermination | EProcessLaunchCloseFlag_TerminateProcessTree;

		return NeedTermination;
	}

	void CPOSIXLaunchContext::f_Close(EProcessLaunchCloseFlag _Flags)
	{
		auto NeedTermination = fp_CloseTermination(_Flags);
		bool bNeedWait;
		{
			DMibLock(mp_NeedTerminationLock);
			mp_NeedTermination = NeedTermination;
			if (_Flags & (EProcessLaunchCloseFlag_LingerUntilDone | EProcessLaunchCloseFlag_BlockOnExit))
				mp_bNeedWait = true;
			mp_bClosed = true;
			mp_bCloseRequested = true;
			bNeedWait = mp_bNeedWait;
			fp_Wakeup();
		}

		// The launch thread can be done with a process that has exited while descendants live on
		if ((NeedTermination & EProcessLaunchCloseFlag_TerminateProcessTree) && mp_bReaped.f_Load())
		{
			NStr::CStr Errors;
			f_TerminateTree(Errors);
		}
		if (_Flags & EProcessLaunchCloseFlag_BlockOnExit || !bNeedWait) // If we are not lingering we need to make sure that the thread is stopped
			f_Stop(true);
	}

	bool CPOSIXLaunchContext::f_IsRunning()
	{
		return (f_GetState() == NThread::EThreadState_Running);
	}

	// A write to a pipe can return before all the data is written when the thread is interrupted, such as when the kernel tears down an io_uring
	// that the thread used. The launch thread reports an error as output, as it calls the output callbacks without synchronizing with the threads
	// that write. A write that the end of the launch cancels ends without an error, as one to a process that closed its stdin does.
	NStr::CStr CPOSIXLaunchContext::fp_SendStdIn(void const *_pData, umint _nBytes)
	{
		int ErrNo = 0;
		{
			DMibLock(mp_PipeLock);
			if (mp_StdinWrite == -1)
				return {};

			// The write waits for room in the pipe in a poll that the cancellation also wakes
			int Flags = fcntl(mp_StdinWrite, F_GETFL);
			if (Flags != -1 && !(Flags & O_NONBLOCK))
				fcntl(mp_StdinWrite, F_SETFL, Flags | O_NONBLOCK);

			// The cancellation is checked before each write, as a descendant that drains stdin lets the writes go on without waiting
			uint8 const *pData = (uint8 const *)_pData;
			while (_nBytes && !mp_bStdInCancelled.f_Load())
			{
				ssize_t nWritten = write(mp_StdinWrite, pData, _nBytes);
				if (nWritten < 0)
				{
					int WriteErrNo = errno;
					if (WriteErrNo == EINTR)
						continue;

					if (WriteErrNo == EAGAIN || WriteErrNo == EWOULDBLOCK)
					{
						pollfd ToPoll[2] = {};
						ToPoll[0].fd = mp_StdinWrite;
						ToPoll[0].events = POLLOUT;
						ToPoll[1].fd = mp_StdInCancelPipeRead;
						ToPoll[1].events = POLLRDNORM;
						if (poll(ToPoll, 2, -1) == -1)
						{
							int PollErrNo = errno;
							if (PollErrNo != EINTR)
							{
								ErrNo = PollErrNo;
								break;
							}
						}

						continue;
					}

					if (WriteErrNo != EPIPE) // EPIPE means that the process closed its stdin
						ErrNo = WriteErrNo;
					break;
				}

				pData += nWritten;
				_nBytes -= umint(nWritten);
			}
		}

		if (!ErrNo)
			return {};

		NStr::CStr Error = NMib::NPlatform::fg_FormatErrno("write (process launch stdin)", ErrNo);
		{
			DMibLock(mp_StdInErrorLock);

			// Once the launch thread has reported its last output, the process has exited or the launch has been closed, so the error only goes
			// back to the caller
			if (!mp_bStdInErrorsReported)
			{
				mp_StdInErrors += Error + "\n";
				mp_bStdInErrorsPending.f_Store(true);
				fp_Wakeup();
			}
		}

		return Error;
	}

	// The cancel pipe stays readable once written, so every write that waits for room afterwards ends too
	void CPOSIXLaunchContext::fp_CancelStdInWrites()
	{
		if (mp_bStdInCancelled.f_Exchange(true))
			return;

		ch8 Cancel = 0;
		while (write(mp_StdInCancelPipeWrite, &Cancel, sizeof(Cancel)) == -1 && errno == EINTR)
			;
	}

	void CPOSIXLaunchContext::fp_ReportStdInErrors(bool _bLast)
	{
		NStr::CStr Errors;
		{
			DMibLock(mp_StdInErrorLock);
			mp_bStdInErrorsPending.f_Store(false);
			fg_Swap(Errors, mp_StdInErrors);
			if (_bLast)
				mp_bStdInErrorsReported = true;
		}

		if (!Errors.f_IsEmpty())
			fp_OnOutput(EProcessLaunchOutputType_GeneralError, Errors);
	}

	NStr::CStr CPOSIXLaunchContext::f_SendText(NStr::CStrIO const &_Text)
	{
		return fp_SendStdIn(_Text.f_GetStr(), _Text.f_GetLen());
	}

	void CPOSIXLaunchContext::f_CloseStdIn()
	{
		DMibLock(mp_PipeLock);
		if (mp_StdinWrite == -1)
			return;

		fp_DestroyPipe(mp_StdinWrite);
	}

	NStr::CStr CPOSIXLaunchContext::f_SendBinary(NContainer::CIOByteVector const &_Data)
	{
		return fp_SendStdIn(_Data.f_GetArray(), _Data.f_GetLen());
	}

	fp64 CPOSIXLaunchContext::f_GetRunningTime()
	{
		DMibLock(mp_ExitTimeLock);
		if (f_IsRunning())
			return mp_TimeSinceStart.f_GetTime();
		else
			return mp_ExitTime;
	}

	umint CPOSIXLaunchContext::f_GetID()
	{
		return mp_ProcessID.f_Load();
	}

	void CPOSIXLaunchContext::f_Cancel()
	{
		DMibLock(mp_NeedTerminationLock);
		mp_bNeedWait = false;
		mp_bOutputWithoutPausing = true; // The shutdown of the process waits for its launches, whose consumers can be gone
		fp_Wakeup();
	}

	bool CPOSIXLaunchContext::f_OverallStatsAvailable() const
	{
		return mp_bOverallStatsAvailable.f_Load();
	}

	void CPOSIXLaunchContext::fp_UpdateOverallStats
		(
			rusage const &_RUsage
#ifdef DPlatformFamily_macOS
			, proc_taskallinfo const *_pTaskInfo
#endif
		)
	{
		{
			DMibLock(mp_OverallStatsLock);
			mp_Overall_RUsage = _RUsage;
#ifdef DPlatformFamily_macOS
			if (_pTaskInfo)
				mp_Overall_TaskInfo = *_pTaskInfo;
#endif
		}

		mp_bOverallStatsAvailable.f_Store(1);
	}
}

auto NMib::NProcess::NPlatform::fg_ProcessLaunch_Open(CProcessLaunchParams const &_Params, NStorage::TCSharedPointer<NPrivate::CUnhandledOutput> &&_pUnhandledOutput) -> void *
{
	NStorage::TCSharedPointer<NPlatform::CPOSIXLaunchContext> pRedir = fg_Construct();

	pRedir->m_RefCount.f_Increase(DIfRefCountDebugging(pRedir->m_DebugSelfRef));

	auto CleanupRef = fg_OnScopeExit
		(
			[&]()
			{
				pRedir->m_RefCount.f_Decrease(DIfRefCountDebugging(pRedir->m_DebugSelfRef));
			}
		)
	;

	pRedir->f_Open(_Params, fg_Move(_pUnhandledOutput));

	CleanupRef.f_Clear();

	return pRedir.f_Get();
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_Start(void *_pLaunch, EProcessLaunchCloseFlag _Flags)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	pLaunch->f_Start(_Flags);
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_Close(void *_pLaunch, EProcessLaunchCloseFlag _Flags)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	pLaunch->f_Close(_Flags);
	if (pLaunch->m_RefCount.f_Decrease(DIfRefCountDebugging(pLaunch->m_DebugSelfRef)) == 0)
		fg_DeleteObject(NMemory::CDefaultAllocator(), pLaunch);
}

bool NMib::NProcess::NPlatform::fg_ProcessLaunch_IsRunning(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_IsRunning();
}

NMib::NStr::CStr NMib::NProcess::NPlatform::fg_ProcessLaunch_SendStdIn(void *_pLaunch, NMib::NStr::CStrIO const &_Data)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_SendText(_Data);
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_CloseStdIn(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	pLaunch->f_CloseStdIn();
}

NMib::NStr::CStr NMib::NProcess::NPlatform::fg_ProcessLaunch_SendStdInBinary(void *_pLaunch, NContainer::CIOByteVector const &_Data)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_SendBinary(_Data);
}

fp64 NMib::NProcess::NPlatform::fg_ProcessLaunch_GetRunningTime(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_GetRunningTime();
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_StopGroup(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	NMib::NStr::CStr Error;
	if (!pLaunch->f_Signal(SIGTERM, true, Error))
		DMibError(Error);
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_TerminateTree(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	NMib::NStr::CStr Error;
	if (!pLaunch->f_TerminateTree(Error))
		DMibError(Error);

	// A termination that doesn't kill the process itself throws, so the output ends at the termination only once the process is gone
	pLaunch->f_ReadTerminatedTreeOutput();
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_Stop(void *_pLaunch)
{
	fg_ProcessLaunch_Signal(_pLaunch, SIGTERM);
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_Signal(void *_pLaunch, int32 _Signal)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	NMib::NStr::CStr Error;
	if (!pLaunch->f_Signal(_Signal, false, Error))
		DMibError(Error);
}

umint NMib::NProcess::NPlatform::fg_ProcessLaunch_GetID(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_GetID();
}

NMib::NProcess::CProcessStatistics NMib::NProcess::NPlatform::fg_ProcessLaunch_GetExecutionStatistics(void *_pLaunch)
{
	CProcessStatistics Stats;

#ifdef DPlatformFamily_macOS
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	[[maybe_unused]] int nBytes;
	proc_taskallinfo TaskInfoAll = {0};
	nBytes = proc_pidinfo(pLaunch->f_GetID(), PROC_PIDTASKINFO, 0, &TaskInfoAll.ptinfo, sizeof(TaskInfoAll.ptinfo));
	nBytes = proc_pidinfo(pLaunch->f_GetID(), PROC_PIDTBSDINFO, 0, &TaskInfoAll.pbsd, sizeof(TaskInfoAll.pbsd));

	if (nBytes <= 0)
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {}\n", NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else if (nBytes < sizeof(TaskInfoAll.pbsd))
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {} < {} = {}\n", nBytes, (sizeof(TaskInfoAll)), NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else
		fg_ConvertExecutionStatistics(Stats, TaskInfoAll);
#endif

	return Stats;
}

NMib::NProcess::CProcessStatistics NMib::NProcess::NPlatform::fg_ProcessLaunch_GetMemoryStatistics(void *_pLaunch)
{
	NMib::NProcess::CProcessStatistics Stats;

#ifdef DPlatformFamily_macOS
	NMib::NProcess::NPlatform::CPOSIXLaunchContext *pLaunch = NMib::fg_AutoStaticCast(_pLaunch);
	int nBytes;
	proc_taskinfo TaskInfo = {0};
	nBytes = proc_pidinfo(pLaunch->f_GetID(), PROC_PIDTASKINFO, 0, &TaskInfo, sizeof(TaskInfo));

	if (nBytes <= 0)
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {}\n", NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else if (nBytes < sizeof(TaskInfo))
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {} < {} = {}\n", nBytes, (sizeof(TaskInfo)), NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else
		NMib::NProcess::NPlatform::fg_ConvertMemoryStatistics(Stats, TaskInfo);
#endif

	return Stats;
}

NMib::NProcess::CProcessStatistics NMib::NProcess::NPlatform::fg_ProcessLaunch_GetOverallExecutionStatistics(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_OverallExecutionStatistics();
}

NMib::NProcess::CProcessStatistics NMib::NProcess::NPlatform::fg_ProcessLaunch_GetOverallMemoryStatistics(void *_pLaunch)
{
	NPlatform::CPOSIXLaunchContext *pLaunch = fg_AutoStaticCast(_pLaunch);
	return pLaunch->f_OverallMemoryStatistics();
}

void NMib::NProcess::NPlatform::fg_Process_GetMemoryCurrentStatistics(void *_pProcess, CProcessStatistics &_Stats)
{
#ifdef DPlatformFamily_macOS
	umint ProcessID = (umint)_pProcess;
	int nBytes;
	proc_taskinfo TaskInfo = {0};
	nBytes = proc_pidinfo(ProcessID, PROC_PIDTASKINFO, 0, &TaskInfo, sizeof(TaskInfo));

	if (nBytes <= 0)
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {}\n", NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else if (nBytes < sizeof(TaskInfo))
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {} < {} = {}\n", nBytes, (sizeof(TaskInfo)), NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else
		fg_ConvertMemoryStatistics(_Stats, TaskInfo);
#endif
}

void NMib::NProcess::NPlatform::fg_Process_GetExecutionCurrentStatistics(void *_pProcess, CProcessStatistics &_Stats)
{
#ifdef DPlatformFamily_macOS
	umint ProcessID = (umint)_pProcess;
	[[maybe_unused]] int nBytes;
	proc_taskallinfo TaskInfoAll = {0};
	nBytes = proc_pidinfo(ProcessID, PROC_PIDTASKINFO, 0, &TaskInfoAll.ptinfo, sizeof(TaskInfoAll.ptinfo));
	nBytes = proc_pidinfo(ProcessID, PROC_PIDTBSDINFO, 0, &TaskInfoAll.pbsd, sizeof(TaskInfoAll.pbsd));

	if (nBytes <= 0)
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {}\n", NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else if (nBytes < sizeof(TaskInfoAll.pbsd))
	{
		int ErrNo = errno;
		(void)ErrNo;
		//DMibDTrace("proc_pidinfo {} < {} = {}\n", nBytes, (sizeof(TaskInfoAll)), NMib::NPlatform::fg_FormatErrno("", ErrNo));
	}
	else
		fg_ConvertExecutionStatistics(_Stats, TaskInfoAll);
#endif
}

void NMib::NProcess::NPlatform::fg_Process_GetMemoryOverallStatistics(void *_pProcess, CProcessStatistics &_Stats)
{
}

void NMib::NProcess::NPlatform::fg_Process_GetExecutionOverallStatistics(void *_pProcess, CProcessStatistics &_Stats)
{
}

void NMib::NProcess::NPlatform::fg_ProcessLaunch_CancelAll()
{
	auto &SubProcess = *NPlatform::g_SubSystem_Process_Platform_POSIX_Launch;
	bool bDoneCancel = false;
	while (1)
	{
		{
			DMibLock(SubProcess.m_LaunchesLock);
			if (SubProcess.m_Launches.f_IsEmpty())
				return;
			if (!bDoneCancel)
			{
				bDoneCancel = true;
				for (auto iLaunch = SubProcess.m_Launches.f_GetIterator(); iLaunch; ++iLaunch)
					static_cast<NPlatform::CPOSIXLaunchContext *>(iLaunch.f_GetCurrent())->f_Cancel();
			}
		}
		NMib::NSys::fg_Thread_Sleep(0.001);
	}
}

void NMib::NProcess::NPlatform::fg_Process_RegisterURLHandler(NMib::NStr::CStr const &_Protocol, NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params)
{
#ifdef DPlatformFamily_macOS
	NPlatform::fg_MacOS_RegisterURLHandler(_Protocol, _ExePath, _Params);
#elif defined(DPlatformFamily_Linux)
	NPlatform::fg_Linux_RegisterURLHandler(_Protocol, _ExePath, _Params);
#endif
}

void NMib::NProcess::NPlatform::fg_Process_DeRegisterURLHandler(NMib::NStr::CStr const &_Protocol)
{
#ifdef DPlatformFamily_macOS
	NPlatform::fg_MacOS_DeRegisterURLHandler(_Protocol);
#elif defined(DPlatformFamily_Linux)
	NPlatform::fg_Linux_DeRegisterURLHandler(_Protocol);
#endif
}

void NMib::NProcess::NPlatform::fg_Process_RegisterAtStartup(NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params, NMib::NStr::CStr const &_Name)
{
#ifdef DPlatformFamily_macOS
	NPlatform::fg_MacOS_Process_RegisterAtStartup(_ExePath, _Params, _Name);
#elif defined(DPlatformFamily_Linux)
	NPlatform::fg_Linux_Process_RegisterAtStartup(_ExePath, _Params, _Name);
#endif
	// DMibPDebugBreak; // Not implemented
}

void NMib::NProcess::NPlatform::fg_Process_DeRegisterAtStartup(NMib::NStr::CStr const &_ExePath, NMib::NStr::CStr const &_Params, NMib::NStr::CStr const &_Name)
{
#ifdef DPlatformFamily_macOS
	NPlatform::fg_MacOS_Process_DeRegisterAtStartup(_ExePath, _Params, _Name);
#elif defined(DPlatformFamily_Linux)
	NPlatform::fg_Linux_Process_DeRegisterAtStartup(_ExePath, _Params, _Name);
#endif
	// DMibPDebugBreak; // Not implemented
}

NMib::NProcess::EProcessElevation NMib::NProcess::NPlatform::fg_Process_GetElevation()
{
	if (geteuid() == 0 && getuid() != 0)
		return EProcessElevation_IsElevated;
	else if (geteuid() == 0 && getuid() == 0)
		return EProcessElevation_IsRoot;

	return EProcessElevation_IsNotElevated;
}
