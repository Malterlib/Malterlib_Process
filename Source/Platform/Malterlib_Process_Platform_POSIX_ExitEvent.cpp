// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>

#include "Malterlib_Process_Platform_POSIX_ExitEvent.h"

#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef DPlatformFamily_macOS
#	include <sys/event.h>
#	include <sys/time.h>
#elif defined(DPlatformFamily_Linux)
#	include <sys/syscall.h>

	// Some Linux headers lack SYS_pidfd_open. The supported Linux architectures use the same system call number.
#	ifndef SYS_pidfd_open
#		define SYS_pidfd_open 434 // NOLINT(malterlib-macro-naming): Match the Linux header spelling.
#	endif
#endif

namespace NMib::NProcess::NPlatform
{
	namespace
	{
		bool fg_IsUnreapedChild(pid_t _ProcessID)
		{
			siginfo_t Info = {};
			int Result;
			do
				Result = waitid(P_PID, id_t(_ProcessID), &Info, WEXITED | WNOHANG | WNOWAIT);
			while (Result == -1 && errno == EINTR);

			return Result == 0;
		}
	}

	// Only watch children that the launch can reap. Opening a document on macOS can return the ID of an existing application, whose
	// lifetime is independent of the request.
	CProcessExitEvent::CProcessExitEvent(pid_t _ProcessID)
	{
		if (_ProcessID <= 0 || !fg_IsUnreapedChild(_ProcessID))
			return;

#ifdef DPlatformFamily_macOS
		int Queue = kqueue();
		if (Queue == -1)
			return;

		struct kevent Event;
		EV_SET(&Event, uintptr_t(_ProcessID), EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
		if (kevent(Queue, &Event, 1, nullptr, 0, nullptr) == -1)
		{
			close(Queue);
			return;
		}

		mp_FileDescriptor = Queue;
#elif defined(DPlatformFamily_Linux)
		mp_FileDescriptor = int(syscall(SYS_pidfd_open, _ProcessID, 0));
#endif
	}

	CProcessExitEvent::~CProcessExitEvent()
	{
		if (mp_FileDescriptor != -1)
			close(mp_FileDescriptor);
	}

	// Returns -1 when no exit descriptor is available, including for a process the caller cannot reap.
	int CProcessExitEvent::f_GetFileDescriptor() const
	{
		return mp_FileDescriptor;
	}
}
