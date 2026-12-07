// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Core/Core>

#include <sys/types.h>

namespace NMib::NProcess::NPlatform
{
	// The launch can poll this descriptor alongside the output pipes to detect a child's exit.
	struct CProcessExitEvent
	{
		CProcessExitEvent(pid_t _ProcessID);
		~CProcessExitEvent();

		CProcessExitEvent(CProcessExitEvent const &_Other) = delete;
		CProcessExitEvent &operator = (CProcessExitEvent const &_Other) = delete;

		int f_GetFileDescriptor() const;

	private:
		int mp_FileDescriptor = -1;
	};
}
