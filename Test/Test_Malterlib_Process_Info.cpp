// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Concurrency/ThreadSafeQueue>
#include <Mib/Process/Platform>

#ifndef DPlatformFamily_Windows
#	include <unistd.h>
#endif

namespace
{
	struct CProcessInfo_Tests : public CTest
	{
		CProcessInfo_Tests();

		void f_DoTests();
	};

	CProcessInfo_Tests::CProcessInfo_Tests()
	{
	}

	void CProcessInfo_Tests::f_DoTests()
	{
		DMibTestSuite("WaitForTermination")
		{
			// A process can install termination handlers one after another, as each command of a command line client does
			umint nInstalled = 0;
			for (umint iHandler = 0; iHandler < 3; ++iHandler)
			{
				auto Handler = NMib::NProcess::NPlatform::fg_Process_WaitForTermination
					(
						[]
						{
						}
					)
				;
				if (Handler)
					++nInstalled;
			}
			DMibExpect(nInstalled, ==, umint(3));
		};

		DMibTestSuite("ProcessGroupID")
		{
			umint ThisProcessID = NMib::NProcess::NPlatform::fg_Process_GetCurrentUID();

			bool bFound = false;
			for (auto const &Process : NMib::NProcess::NPlatform::fg_Process_Enum(NMib::NProcess::EProcessInfoFlag_ProcessGroupID))
			{
				if (Process.m_ProcessID != ThisProcessID)
					continue;

				bFound = true;
#ifdef DPlatformFamily_Windows
				DMibExpect(Process.m_ProcessGroupID, ==, umint(0));
#else
				DMibExpect(Process.m_ProcessGroupID, ==, umint(getpgrp()));
#endif
			}
			DMibExpectTrue(bFound);
		};

		DMibTestSuite("BootIdentifier")
		{
			NMib::NStr::CStr Identifier = NMib::NProcess::NPlatform::fg_Process_GetBootIdentifier();
			DMibExpect(Identifier, !=, "");
			DMibExpect(NMib::NProcess::NPlatform::fg_Process_GetBootIdentifier(), ==, Identifier);
		};

		DMibTestSuite("VersionInfo")
		{
			NMib::NProcess::CVersionInfo VersionInfo;
			NMib::NProcess::NPlatform::fg_Process_GetVersionInfo(NMib::NFile::CFile::fs_GetProgramPath(), VersionInfo);

			DMibTest(DMibExpr(VersionInfo.m_Major) == DMibExpr(DProductVersionMajor));
			DMibTest(DMibExpr(VersionInfo.m_Minor) == DMibExpr(DProductVersionMinor));
			DMibTest(DMibExpr(VersionInfo.m_Revision) == DMibExpr(DProductVersionRevision));
			DMibTest(DMibExpr(VersionInfo.m_MinorRevision) == DMibExpr(0));
			DMibTest(DMibExpr(VersionInfo.m_Branch) == DMibExpr(DMalterlibBranch));
			// DMibTrace("BuildTime: {}\r\n", fg_GetFullTimeStr(VersionInfo.m_BuildTime));
		};
	}

	DMibTestRegister(CProcessInfo_Tests, Malterlib::Process);
}

