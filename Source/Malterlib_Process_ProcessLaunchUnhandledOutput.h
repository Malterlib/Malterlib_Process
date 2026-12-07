// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Core/Core>

namespace NMib::NProcess::NPrivate
{
	// The output of one launch that has been read and waits to be handled. The launch stops reading stdout and stderr while more than the limit
	// waits, and reads again once half of it is handled.
	struct CUnhandledOutput
	{
		struct CBytes;
		struct CInputWrite;

		CUnhandledOutput(umint _MaxBytes);

		bool f_IsPaused() const;
		void f_SetOnResume(NFunction::TCFunctionMovable<void ()> &&_fOnResume);

	private:
		void fp_Add(umint _nBytes);
		void fp_Remove(umint _nBytes);
		void fp_BeginInputWrite();
		void fp_EndInputWrite();

		mutable NThread::CMutual mp_Lock;
		NFunction::TCFunctionMovable<void ()> mp_fOnResume;
		umint mp_MaxBytes;
		umint mp_nBytes = 0;
		umint mp_nInputWrites = 0; // Stdin writes in progress, which can wait for the process
		bool mp_bPaused = false;
	};

	// Keeps output counted as unhandled until it is handled or destroyed
	struct CUnhandledOutput::CBytes
	{
		CBytes(NStorage::TCSharedPointer<CUnhandledOutput> const &_pUnhandledOutput, umint _nBytes);
		~CBytes();

		CBytes(CBytes const &_Other) = delete;
		CBytes &operator = (CBytes const &_Other) = delete;

		void f_Handled();

	private:
		NStorage::TCSharedPointer<CUnhandledOutput> mp_pUnhandledOutput;
		umint mp_nBytes;
	};

	// Keeps the output from pausing while a stdin write is in progress
	struct CUnhandledOutput::CInputWrite
	{
		CInputWrite(NStorage::TCSharedPointer<CUnhandledOutput> const &_pUnhandledOutput);
		~CInputWrite();

		CInputWrite(CInputWrite const &_Other) = delete;
		CInputWrite &operator = (CInputWrite const &_Other) = delete;

	private:
		NStorage::TCSharedPointer<CUnhandledOutput> mp_pUnhandledOutput;
	};
}
