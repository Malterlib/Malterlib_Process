// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Core/PlatformSpecific/PosixErrNo>
#include <Mib/Core/PlatformSpecific/LinuxProcFS>

#include "../Malterlib_Process_Platform.h"

#include "Malterlib_Process_Platform_POSIX.h"
#include "Malterlib_Process_Platform_POSIX_PlatformSpecific.h"
#include "Malterlib_Process_Platform_POSIX_PlatformSpecific.h"

#include <signal.h>
#include <errno.h>
#include <linux/limits.h>
#include <sys/prctl.h>
#include <unistd.h>

namespace
{
	// Linux writes the command name unescaped in /proc/<pid>/stat. It can contain ')', so only the last ')' ends the name.
	bool fg_SplitProcStat(ch8 const *_pData, umint _Len, int32 &o_ProcessID, NMib::NStr::CStr &o_Command, NMib::NStr::CStrPtr &o_Fields)
	{
		umint iCommandStart = 0;
		while (iCommandStart < _Len && _pData[iCommandStart] != '(')
			++iCommandStart;

		umint iCommandEnd = _Len;
		while (iCommandEnd > iCommandStart && _pData[iCommandEnd - 1] != ')')
			--iCommandEnd;

		if (iCommandEnd <= iCommandStart + 1)
			return false;

		o_ProcessID = NMib::NStr::CStr(_pData, iCommandStart).f_Trim().f_ToIntExact(int32(-1));
		if (o_ProcessID < 0)
			return false;

		o_Command = NMib::NStr::CStr(_pData + iCommandStart + 1, iCommandEnd - iCommandStart - 2);
		o_Fields.f_SetConstPtr(_pData + iCommandEnd, _Len - iCommandEnd);

		return true;
	}
}

bool NMib::NProcess::NPlatform::fg_Process_IsRunning(umint _ProcessID)
{
	try
	{
		NMib::NStr::CStrNonTracked FileName = NMib::NStr::CStrNonTracked::CFormat("/proc/{}/stat") << _ProcessID;

		if (!NMib::NFile::CFile::fs_FileExists(FileName))
			return false;

		auto FileData = NMib::NPlatform::fg_ReadProcFSNonTracked(FileName);

		int32 ProcessID = 0;
		NMib::NStr::CStr Command;
		NMib::NStr::CStrPtr Fields;
		if (!fg_SplitProcStat(FileData.f_GetArray(), FileData.f_GetLen(), ProcessID, Command, Fields))
			return false;

		aint nParsed;
		NMib::NStr::CStr State;

		(NMib::NStr::CStrPtr::CParse(" {} ") >> State).f_Parse(Fields, nParsed);

		if (nParsed != 1)
			return false;

		// /proc can still show an exited process as a zombie (Z) or, during reaping, as dead (X or x).
		if (State == "Z" || State == "X" || State == "x")
			return false;

		return true;
	}
	catch (NException::CException const &)
	{
	}

	return false;
}

NMib::NStr::CStr NMib::NProcess::NPlatform::fg_Process_GetOperatingSystemTag(int32 _MajorMax, int32 _MinorMax)
{
	int Major, Minor, Fix;
	EOperatingSystemArch Arch;
	NSys::fg_System_GetOperatingSystemVersion(Major, Minor, Fix, Arch);

	if (Major > _MajorMax || (Major == _MajorMax && Minor > _MinorMax))
	{
		Major = _MajorMax;
		Minor = _MinorMax;
	}

	return (NStr::CStr::CFormat("Linux{}.{}") << Major << Minor).f_GetStr();
}

NMib::NStr::CStr NMib::NProcess::NPlatform::fg_Process_GetOperatingSystemDescription()
{
	int Major, Minor, Fix;
	EOperatingSystemArch Arch;
	NSys::fg_System_GetOperatingSystemVersion(Major, Minor, Fix, Arch);

	return (NStr::CStr::CFormat("Linux {}.{}") << Major << Minor).f_GetStr();
}

uint64 NMib::NProcess::NPlatform::fg_Process_GetPhysicalMemory()
{
	return uint64(sysconf(_SC_PHYS_PAGES)) * uint64(sysconf(_SC_PAGE_SIZE));
}

namespace
{
	struct CProcInfo
	{
		int32 m_ProcessID;
		int32 m_ParentProcessID;
		int32 m_ProcessGroupID;
		uint64 m_StartTime;
		NMib::NStr::CStr m_Name;
	};

	NMib::NContainer::TCVector<CProcInfo> fg_Linux_Process_GetAllRunning()
	{
		NMib::NContainer::TCVector<CProcInfo> Return;

		auto Files = NMib::NFile::CFile::fs_FindFiles("/proc/*", NMib::NFile::EFileAttrib_Directory, false, false);

		for (auto iFile = Files.f_GetIterator(); iFile; ++iFile)
		{
			int32 ProcessID = NMib::NStr::CStr(NMib::NFile::CFile::fs_GetFile(*iFile)).f_ToIntExact(int32(-1));
			if (ProcessID >= 0)
			{
				try
				{
					auto FileData = NMib::NPlatform::fg_ReadProcFS(NMib::NStr::CFStr256::CFormat("/proc/{}/stat") << ProcessID);

					int32 ParsedProcessID = 0;
					NMib::NStr::CStr Command;
					NMib::NStr::CStrPtr Fields;
					if (!fg_SplitProcStat(FileData.f_GetArray(), FileData.f_GetLen(), ParsedProcessID, Command, Fields))
						continue;

					aint nParsed;
					NMib::NStr::CStr State;
					int32 ParentProcessID = 0;
					int32 ProcessGroupID = 0;
					int32 SessionID = 0;
					int32 TerminalNumber = 0;
					int32 TerminalProcessGroupID = 0;
					uint32 Flags = 0;
					uint64 nMinorFaults = 0;
					uint64 nChildMinorFaults = 0;
					uint64 nMajorFaults = 0;
					uint64 nChildMajorFaults = 0;
					uint64 UserTime = 0;
					uint64 SystemTime = 0;
					int64 ChildUserTime = 0;
					int64 ChildSystemTime = 0;
					int64 Priority = 0;
					int64 Nice = 0;
					int64 nThreads = 0;
					int64 IntervalTimerValue = 0;
					uint64 StartTime = 0;

					(
						NMib::NStr::CStrPtr::CParse(" {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} ")
						>> State
						>> ParentProcessID
						>> ProcessGroupID
						>> SessionID
						>> TerminalNumber
						>> TerminalProcessGroupID
						>> Flags
						>> nMinorFaults
						>> nChildMinorFaults
						>> nMajorFaults
						>> nChildMajorFaults
						>> UserTime
						>> SystemTime
						>> ChildUserTime
						>> ChildSystemTime
						>> Priority
						>> Nice
						>> nThreads
						>> IntervalTimerValue
						>> StartTime
					)
					.f_Parse(Fields, nParsed);

					if (nParsed == 20)
					{
						auto &New = Return.f_Insert();
						New.m_ProcessID = ParsedProcessID;
						New.m_ParentProcessID = ParentProcessID;
						New.m_ProcessGroupID = ProcessGroupID;
						New.m_StartTime = StartTime;
						New.m_Name = NMib::fg_Move(Command);
					}
				}
				catch (NMib::NException::CException const &)
				{
				}
			}
		}

		return Return;
	}

	struct CProcessEntry
	{
		~CProcessEntry();

		pid_t f_GetID() const;
		void f_MapProcess(pid_t _ID);
		void f_MapProcessParent(pid_t _ID, pid_t _ParentID);
		bool f_KillTree(NMib::NStr::CStr &_Log, aint _Depth = 0);
		bool f_PauseTree();

		DMibListLinkDS_Link(CProcessEntry, m_Link);
		DMibListLinkDS_List(CProcessEntry, m_Link) m_Children;

		NMib::NContainer::TCMap<pid_t, CProcessEntry> m_AllProcesses;

		void *m_pPausedToken = nullptr;
		bool m_bTriedPause = false;
	};

	pid_t CProcessEntry::f_GetID() const
	{
		return NMib::NContainer::TCMap<pid_t, CProcessEntry>::fs_GetKey(this);
	}

	CProcessEntry::~CProcessEntry()
	{
		if (m_pPausedToken)
			NMib::NProcess::NPlatform::fg_Process_Resume(f_GetID(), m_pPausedToken);
	}

	void CProcessEntry::f_MapProcess(pid_t _ID)
	{
		m_AllProcesses[_ID];
	}

	void CProcessEntry::f_MapProcessParent(pid_t _ID, pid_t _ParentID)
	{
		CProcessEntry &Entry = m_AllProcesses[_ID];

		CProcessEntry *pParent = m_AllProcesses.f_FindEqual(_ParentID);

		if (!pParent)
			return;

		pParent->m_Children.f_Insert(Entry);
	}

	bool CProcessEntry::f_PauseTree()
	{
		bool bRet = false;
		if (!m_pPausedToken && !m_bTriedPause)
		{
			m_pPausedToken = NMib::NProcess::NPlatform::fg_Process_Pause(f_GetID());
			m_bTriedPause = true;
			bRet = true;
		}
		for (auto iChild = m_Children.f_GetIterator(); iChild; ++iChild)
		{
			if (iChild->f_PauseTree())
				bRet = true;
		}
		return bRet;
	}

	// Returns true if kill succeeds for this process or reports ESRCH. Add descendant errors to the diagnostic string.
	bool CProcessEntry::f_KillTree(NMib::NStr::CStr &_Log, aint _Depth)
	{
		bool bGone = true;
		if (kill(f_GetID(), SIGKILL))
		{
			int ErrNo = errno;
			bGone = ErrNo == ESRCH;
			_Log += NMib::NPlatform::fg_FormatErrno(NMib::NStr::CStr::CFormat("kill({}) when killing processes recursively") << f_GetID(), ErrNo);
			_Log += DMibNewLine;
		}
		for (auto iChild = m_Children.f_GetIterator(); iChild; ++iChild)
			iChild->f_KillTree(_Log, _Depth + 1);

		return bGone;
	}
}

bool NMib::NProcess::NPlatform::fg_Linux_Process_TerminateTree(pid_t _ProcessID, NStr::CStr &_Errors)
{
	CProcessEntry Root;
	bool bTerminated = false;
	while (true)
	{
		uint64 ThisStartTime;
		bool bFoundThis = false;
		auto RunningProcesses = fg_Linux_Process_GetAllRunning();
		for (auto iProcess = RunningProcesses.f_GetIterator(); iProcess; ++iProcess)
		{
			Root.f_MapProcess(iProcess->m_ProcessID);
			if (iProcess->m_ProcessID == _ProcessID)
			{
				ThisStartTime = iProcess->m_StartTime;
				bFoundThis = true;
			}
		}
		if (!bFoundThis)
		{
			_Errors += "Could not find process to terminate in process list";
			return false;
		}
		for (auto iProcess = RunningProcesses.f_GetIterator(); iProcess; ++iProcess)
		{
			if (iProcess->m_StartTime >= ThisStartTime)
			{
				// Only consider processes that has started after our current process to not catch orphaned processes
				Root.f_MapProcessParent(iProcess->m_ProcessID, iProcess->m_ParentProcessID);
			}
		}
		auto pProcess = Root.m_AllProcesses.f_FindEqual(_ProcessID);
		DMibFastCheck(pProcess);
		if (pProcess)
		{
			if (!pProcess->f_PauseTree())
			{
				// Stop scanning once every process in the tree has had a chance to pause.
				bTerminated = pProcess->f_KillTree(_Errors, 0);
				break;
			}
		}
	}

	return bTerminated;
}

NMib::NContainer::TCVector<NMib::NProcess::NPlatform::CPOSIXProcessInfo> NMib::NProcess::NPlatform::fg_Posix_ImpSpecefic_EnumProcesses()
{
	NMib::NContainer::TCVector<CPOSIXProcessInfo> Ret;
	auto Processes = fg_Linux_Process_GetAllRunning();
	for (auto iProcess = Processes.f_GetIterator(); iProcess; ++iProcess)
	{
		auto &Process = *iProcess;
		auto &New = Ret.f_Insert();
		New.m_ProcessID = Process.m_ProcessID;
		New.m_ParentProcessID = Process.m_ParentProcessID;
		New.m_StartTime = Process.m_StartTime;
	}
	return Ret;
}

namespace
{
	template <typename tf_CStr>
	bool fg_ResolveSymbolicLink(tf_CStr const &_FileFrom, tf_CStr &o_FileTo)
	{
		using namespace NMib;
		using namespace NMib::NStr;

		static_assert(tf_CStr::mc_Type == EStrType_UTF && sizeof(typename tf_CStr::CChar) == 1);

		tf_CStr NewString;
		auto nChars = readlink(_FileFrom.f_GetStr(), NewString.f_GetStr(PATH_MAX + 1), PATH_MAX);
		if (nChars < 0)
			return false;

		NewString.f_SetAt(nChars, 0);
		NewString.f_TrimSize();

		o_FileTo = fg_Move(NewString);
		return true;
	}
}

// Differs after every start of the system and between containers, which have process IDs of their own. Process IDs and start times that were saved
// with another identifier say nothing about the processes here.
NMib::NStr::CStr NMib::NProcess::NPlatform::fg_Process_GetBootIdentifier()
{
	auto FileData = NMib::NPlatform::fg_ReadProcFS("/proc/sys/kernel/random/boot_id");

	NStr::CStr Identifier = NStr::CStr((ch8 const *)FileData.f_GetArray(), FileData.f_GetLen()).f_Trim();
	if (!Identifier)
		DMibError("Could not read the boot identifier of the system");

	// A kernel without PID namespaces does not have this.
	NStr::CStr NamespacePath = "/proc/self/ns/pid";
	if (NFile::CFile::fs_FileExists(NamespacePath, NFile::EFileAttrib_Link))
		Identifier += "/" + NFile::CFile::fs_ResolveSymbolicLink(NamespacePath);

	return Identifier;
}

auto NMib::NProcess::NPlatform::fg_Process_Enum(NProcess::EProcessInfoFlag _ToGet, NContainer::TCVector<NProcess::CProcessInfo> *_pOldEnum)
	-> NMib::NContainer::TCVector<NMib::NProcess::CProcessInfo>
{
	NContainer::TCVector<NProcess::CProcessInfo> Ret;

	NContainer::TCMap<umint, NProcess::CProcessInfo *> OldInfo;

	if (_pOldEnum)
	{
		for (auto iOld = _pOldEnum->f_GetIterator(); iOld; ++iOld)
			OldInfo[iOld->m_ProcessID] = &*iOld;
	}

	NException::CDisableExceptionTraceScope DisableTrace;

	auto Processes = fg_Linux_Process_GetAllRunning();
	for (auto iProcess = Processes.f_GetIterator(); iProcess; ++iProcess)
	{
		auto &Process = *iProcess;
		if (auto pOld = OldInfo.f_FindEqual(umint(Process.m_ProcessID)))
		{
			if ((*pOld)->m_StartTime == Process.m_StartTime)
			{
				Ret.f_Insert(fg_Move(*pOld));
				Ret.f_GetLast().m_ProcessGroupID = _ToGet & NProcess::EProcessInfoFlag_ProcessGroupID ? umint(Process.m_ProcessGroupID) : 0; // A process can change its group.
				continue;
			}
		}

		auto &New = Ret.f_Insert();
		New.m_ProcessID = Process.m_ProcessID;
		New.m_StartTime = Process.m_StartTime;

		if (_ToGet & NProcess::EProcessInfoFlag_ParentProcessID)
			New.m_ParentProcessID = Process.m_ParentProcessID;
		if (_ToGet & NProcess::EProcessInfoFlag_ProcessGroupID)
			New.m_ProcessGroupID = Process.m_ProcessGroupID;
		if (_ToGet & NProcess::EProcessInfoFlag_FileName)
			New.m_FileName = fg_Move(Process.m_Name);
		if (_ToGet & NProcess::EProcessInfoFlag_FullPath)
		{
			NStr::CStr FullPath;
			if (fg_ResolveSymbolicLink(NStr::fg_Format("/proc/{}/exe", Process.m_ProcessID), FullPath))
				New.m_FullPath = fg_Move(FullPath);
		}
		if (_ToGet & NProcess::EProcessInfoFlag_Args)
		{
			NContainer::TCVector<ch8> FileData;
			if (NMib::NPlatform::fg_ReadProcFS(NMib::NStr::CFStr256::CFormat("/proc/{}/cmdline") << Process.m_ProcessID, FileData))
			{
				ch8 const *pParse = FileData.f_GetArray();
				ch8 const *pEnd = pParse + FileData.f_GetLen() - 1;
				while (pParse < pEnd)
				{
					umint nChars = NStr::fg_StrLen(pParse, pEnd - pParse);
					New.m_Args.f_Insert(NStr::CStr(pParse, nChars));
					pParse += nChars + 1;
				}
			}
		}
		if (_ToGet & NProcess::EProcessInfoFlag_User)
		{
			NContainer::TCVector<ch8> FileData;
			if (NMib::NPlatform::fg_ReadProcFS(NMib::NStr::CFStr256::CFormat("/proc/{}/status") << Process.m_ProcessID, FileData))
			{
				ch8 const *pParse = FileData.f_GetArray();
				ch8 const *pEnd = pParse + FileData.f_GetLen() - 1;
				while (pParse < pEnd)
				{
					auto *pStart = pParse;
					NStr::fg_ParseToEndOfLine(pParse);
					if (NStr::fg_StrStartsWith(pStart, "Uid:"))
					{
						NStr::CStr Line(pStart, pParse - pStart);
						auto *pParse = Line.f_GetStr();
						auto *pStart = pParse;
						NStr::fg_ParseNonWhiteSpaceAndSeparators(pParse, "");
						New.m_RealUID = NStr::CStr(pStart, pParse - pStart);
						NStr::fg_ParseWhiteSpace(pParse);
						pStart = pParse;
						NStr::fg_ParseNonWhiteSpaceAndSeparators(pParse, "");
						New.m_EffectiveUID = NStr::CStr(pStart, pParse - pStart);
					}
					else if (NStr::fg_StrStartsWith(pStart, "Gid:"))
					{
						NStr::CStr Line(pStart, pParse - pStart);
						auto *pParse = Line.f_GetStr();
						auto *pStart = pParse;
						NStr::fg_ParseNonWhiteSpaceAndSeparators(pParse, "");
						New.m_RealGID = NStr::CStr(pStart, pParse - pStart);
						NStr::fg_ParseWhiteSpace(pParse);
						pStart = pParse;
						NStr::fg_ParseNonWhiteSpaceAndSeparators(pParse, "");
						New.m_EffectiveGID = NStr::CStr(pStart, pParse - pStart);
					}

					NStr::fg_ParseEndOfLine(pParse);
				}
			}
		}
	}
	return Ret;
}

umint NMib::NProcess::NPlatform::fg_Process_GetMaxFilesPerProc()
{
	auto FileData = NMib::NPlatform::fg_ReadProcFSNonTracked("/proc/sys/fs/file-max");
	NMib::NStr::CStrPtr Data;
	Data.f_SetConstPtr(FileData.f_GetArray(), FileData.f_GetLen());
	return Data.f_ToInt(umint(0));
}

// Lets the parent process and its descendants attach a debugger, which Yama's ptrace scope 1 otherwise
// limits to ancestors. A debugger the parent launches is a sibling of this process, not an ancestor.
// Without Yama the call fails harmlessly.
void NMib::NProcess::NPlatform::fg_Process_AllowParentToDebug()
{
	prctl(PR_SET_PTRACER, getppid(), 0, 0, 0);
}
