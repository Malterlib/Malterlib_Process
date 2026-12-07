// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#pragma once

#include <Mib/Core/Core>

namespace NMib::NProcess::NPrivate
{
	// Both output pipes share one limit. With a native dispatcher, output counts until the callback returns. The launch actor's
	// dispatched callable holds the count through filtering and logging. The callable releases it when destroyed or passes it to
	// the result handler when the actor invokes a consumer callback. The actor buffers unfinished lines separately.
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
		umint mp_nInputWrites = 0;
		bool mp_bPaused = false;
	};

	// Keep this object alive until the consumer finishes handling the corresponding bytes.
	struct CUnhandledOutput::CBytes
	{
		CBytes(NStorage::TCSharedPointer<CUnhandledOutput> const &_pUnhandledOutput, umint _nBytes);
		CBytes(CBytes &&_Other);
		~CBytes();

		CBytes(CBytes const &_Other) = delete;
		CBytes &operator = (CBytes const &_Other) = delete;

	private:
		NStorage::TCSharedPointer<CUnhandledOutput> mp_pUnhandledOutput;
		umint mp_nBytes;
	};

	// This guard lets the launch keep reading output while the dispatcher waits for room in stdin.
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
