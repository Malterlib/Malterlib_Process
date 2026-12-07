// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include <Mib/Core/Core>
#include <Mib/Process/ProxiedProcessLaunch>
#include <Mib/Concurrency/AsyncResult>
#include <Mib/Concurrency/ThreadSafeQueue>
#include <Mib/Encoding/Base64>
#include <Mib/Process/VirtualProcessLaunch>
#include <Mib/Process/StdIn>

namespace NMib::NProcess::NPrivate
{
	enum EProtocolVersion : uint32
	{
		EProtocolVersion_OutputNotifications = 0x106 // The server sends output with message ID 0, which earlier clients reply to and later ones don't
		, EProtocolVersion_Current           = EProtocolVersion_OutputNotifications
	};

	struct CHandleMessageVisitor;

	template <typename t_CType>
	struct TCTypeToIDImp
	{
	};

	template <typename t_CType>
	struct TCTypeToID
	{
		static constexpr uint32 mc_Value = TCTypeToIDImp<t_CType>::mc_Value;
	};

	template <typename t_CType>
	uint32 const TCTypeToID<t_CType>::mc_Value;

	template <uint32 t_TypeID>
	struct TCIDToType
	{
		static constexpr bool mc_bDefined = false;
	};

	template <uint32 t_TypeID, bool t_bDefined = TCIDToType<t_TypeID>::mc_bDefined>
	struct TCEvalNumTypeID
	{
		static constexpr uint32 mc_Value = TCEvalNumTypeID<t_TypeID + 1>::mc_Value;
	};

	template <uint32 t_TypeID>
	struct TCEvalNumTypeID<t_TypeID, false>
	{
		static constexpr uint32 mc_Value = t_TypeID;
	};

	template <typename tf_CStream, typename tf_CType>
	void fg_FeedTypeID(tf_CStream &_Stream, tf_CType const &_Type)
	{
		_Stream << TCTypeToIDImp<tf_CType>::mc_Value;
	}

#define DProcessProxyProtocolType(d_Type, d_TypeID) \
	template <>\
	struct TCTypeToIDImp<d_Type>\
	{\
		static constexpr uint32 mc_Value = d_TypeID;\
	};\
	template <>\
	struct TCIDToType<d_TypeID>\
	{\
		using CType = d_Type;\
		static constexpr bool mc_bDefined = true;\
		static_assert(TCIDToType<d_TypeID == 0 ? 0 : d_TypeID-1>::mc_bDefined, "Gap detected in type IDs");\
	};

	struct CConnect
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);

			uint32 m_Version;
		};

		CConnect();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

		uint32 m_Version;
	};

	CConnect::CResponse::CResponse()
		: m_Version(EProtocolVersion_Current)
	{
	}

	template <typename tf_CStream>
	void CConnect::CResponse::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << m_Version;
	}

	template <typename tf_CStream>
	void CConnect::CResponse::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> m_Version;
	}

	CConnect::CConnect()
		: m_Version(EProtocolVersion_Current)
	{
	}

	template <typename tf_CStream>
	void CConnect::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << m_Version;
	}

	template <typename tf_CStream>
	void CConnect::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> m_Version;
	}

	struct CDisconnect
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CDisconnect();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
	};

	CDisconnect::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CDisconnect::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CDisconnect::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CDisconnect::CDisconnect()
	{
	}

	template <typename tf_CStream>
	void CDisconnect::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CDisconnect::f_Consume(tf_CStream &_Stream)
	{
	}

	struct CProcessLaunch_Launch
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_Launch(CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags, uint64 _LaunchID);
		CProcessLaunch_Launch();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		CProcessLaunchParams mp_Params;
		EProcessLaunchCloseFlag mp_DestructFlags;
		uint64 mp_LaunchID;
	};

	CProcessLaunch_Launch::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Launch::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Launch::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_Launch::CProcessLaunch_Launch(CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags, uint64 _LaunchID)
		: mp_Params(_Params)
		, mp_DestructFlags(_DestructFlags)
		, mp_LaunchID(_LaunchID)
	{
	}

	CProcessLaunch_Launch::CProcessLaunch_Launch()
		: mp_DestructFlags(EProcessLaunchCloseFlag_None)
		, mp_LaunchID(0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Launch::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_Params;
		_Stream << mp_DestructFlags;
		_Stream << mp_LaunchID;
	}

	template <typename tf_CStream>
	void CProcessLaunch_Launch::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_Params;
		_Stream >> mp_DestructFlags;
		_Stream >> mp_LaunchID;
	}

	struct CProcessLaunch_StateChange
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_StateChange(uint64 _LaunchID, CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart);
		CProcessLaunch_StateChange();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
		NStorage::TCStreamableVariant
			<
				EProcessLaunchState
				, NStorage::TCMember<uint8, EProcessLaunchState_Launched>
				, NStorage::TCMember<NMib::NStr::CStr, EProcessLaunchState_LaunchFailed>
				, NStorage::TCMember<uint32, EProcessLaunchState_Exited>
			>
			mp_State
		;
		fp64 mp_TimeSinceStart;
	};

	CProcessLaunch_StateChange::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_StateChange::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_StateChange::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_StateChange::CProcessLaunch_StateChange(uint64 _LaunchID, CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
		: mp_LaunchID(_LaunchID)
		, mp_TimeSinceStart(_TimeSinceStart)
		, mp_State("Invalid launch state")
	{
		switch (_State.f_GetTypeID())
		{
		case EProcessLaunchState_Launched:
			{
				if (_State.f_Get<EProcessLaunchState_Launched>())
					mp_State = uint8(1);
				else
					mp_State = uint8(0);
			}
			break;
		case EProcessLaunchState_LaunchFailed:
			{
				mp_State = _State.f_Get<EProcessLaunchState_LaunchFailed>();
			}
			break;
		case EProcessLaunchState_Exited:
			{
				mp_State = _State.f_Get<EProcessLaunchState_Exited>();
			}
			break;
		}
	}

	CProcessLaunch_StateChange::CProcessLaunch_StateChange()
		: mp_LaunchID(0)
		, mp_TimeSinceStart(0.0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_StateChange::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
		_Stream << mp_State;
		_Stream << mp_TimeSinceStart;
	}

	template <typename tf_CStream>
	void CProcessLaunch_StateChange::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
		_Stream >> mp_State;
		_Stream >> mp_TimeSinceStart;
	}

	struct CProcessLaunch_Output
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_Output(uint64 _LaunchID, EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output);
		CProcessLaunch_Output();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
		EProcessLaunchOutputType mp_OutputType;
		NMib::NStr::CStr mp_Output;
	};

	CProcessLaunch_Output::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Output::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Output::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_Output::CProcessLaunch_Output(uint64 _LaunchID, EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
		: mp_LaunchID(_LaunchID)
		, mp_OutputType(_OutputType)
		, mp_Output(_Output)
	{
	}

	CProcessLaunch_Output::CProcessLaunch_Output()
		: mp_LaunchID(0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Output::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
		_Stream << mp_OutputType;
		_Stream << mp_Output;
	}

	template <typename tf_CStream>
	void CProcessLaunch_Output::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
		_Stream >> mp_OutputType;
		_Stream >> mp_Output;
	}

	struct CProcessLaunch_Input
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_Input(uint64 _LaunchID, NMib::NStr::CStr const &_Input);
		CProcessLaunch_Input();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
		NMib::NStr::CStr mp_Input;
	};

	CProcessLaunch_Input::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Input::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Input::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_Input::CProcessLaunch_Input(uint64 _LaunchID, NMib::NStr::CStr const &_Input)
		: mp_LaunchID(_LaunchID)
		, mp_Input(_Input)
	{
	}

	CProcessLaunch_Input::CProcessLaunch_Input()
		: mp_LaunchID(0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Input::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
		_Stream << mp_Input;
	}

	template <typename tf_CStream>
	void CProcessLaunch_Input::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
		_Stream >> mp_Input;
	}

	struct CProcessLaunch_CloseInput
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_CloseInput(uint64 _LaunchID);
		CProcessLaunch_CloseInput();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
	};

	CProcessLaunch_CloseInput::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_CloseInput::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_CloseInput::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_CloseInput::CProcessLaunch_CloseInput(uint64 _LaunchID)
		: mp_LaunchID(_LaunchID)
	{
	}

	CProcessLaunch_CloseInput::CProcessLaunch_CloseInput()
		: mp_LaunchID(0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_CloseInput::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
	}

	template <typename tf_CStream>
	void CProcessLaunch_CloseInput::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
	}

	struct CProcessLaunch_Close
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_Close(uint64 _LaunchID, EProcessLaunchCloseFlag _CloseFlag);
		CProcessLaunch_Close();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
		EProcessLaunchCloseFlag mp_CloseFlag;
	};

	CProcessLaunch_Close::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Close::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Close::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_Close::CProcessLaunch_Close(uint64 _LaunchID, EProcessLaunchCloseFlag _CloseFlag)
		: mp_LaunchID(_LaunchID)
		, mp_CloseFlag(_CloseFlag)
	{
	}

	CProcessLaunch_Close::CProcessLaunch_Close()
		: mp_LaunchID(0)
		, mp_CloseFlag(EProcessLaunchCloseFlag_None)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Close::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
		_Stream << mp_CloseFlag;
	}

	template <typename tf_CStream>
	void CProcessLaunch_Close::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
		_Stream >> mp_CloseFlag;
	}

	struct CProcessLaunch_Stop
	{
		struct CResponse
		{
			CResponse();

			template <typename tf_CStream>
			void f_Feed(tf_CStream &_Stream) const;

			template <typename tf_CStream>
			void f_Consume(tf_CStream &_Stream);
		};

		CProcessLaunch_Stop(uint64 _LaunchID);
		CProcessLaunch_Stop();

		template <typename tf_CStream>
		void f_Feed(tf_CStream &_Stream) const;

		template <typename tf_CStream>
		void f_Consume(tf_CStream &_Stream);

		void f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);
		void f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse);

	private:
		uint64 mp_LaunchID;
	};

	CProcessLaunch_Stop::CResponse::CResponse()
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Stop::CResponse::f_Feed(tf_CStream &_Stream) const
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Stop::CResponse::f_Consume(tf_CStream &_Stream)
	{
	}

	CProcessLaunch_Stop::CProcessLaunch_Stop(uint64 _LaunchID)
		: mp_LaunchID(_LaunchID)
	{
	}

	CProcessLaunch_Stop::CProcessLaunch_Stop()
		: mp_LaunchID(0)
	{
	}

	template <typename tf_CStream>
	void CProcessLaunch_Stop::f_Feed(tf_CStream &_Stream) const
	{
		_Stream << mp_LaunchID;
	}

	template <typename tf_CStream>
	void CProcessLaunch_Stop::f_Consume(tf_CStream &_Stream)
	{
		_Stream >> mp_LaunchID;
	}

	DProcessProxyProtocolType(CConnect, 0);
	DProcessProxyProtocolType(CDisconnect, 1);
	DProcessProxyProtocolType(CProcessLaunch_Launch, 2);
	DProcessProxyProtocolType(CProcessLaunch_StateChange, 3);
	DProcessProxyProtocolType(CProcessLaunch_Output, 4);
	DProcessProxyProtocolType(CProcessLaunch_Input, 5);
	DProcessProxyProtocolType(CProcessLaunch_Close, 6);
	DProcessProxyProtocolType(CProcessLaunch_Stop, 7);
	DProcessProxyProtocolType(CProcessLaunch_CloseInput, 8);

#define DProcessProxyProtocolNumTypeID 9

#undef DProcessProxyProtocolType

	static_assert(DProcessProxyProtocolNumTypeID == TCEvalNumTypeID<0>::mc_Value, "Num type ids incorrectly defined");

	template <typename tf_CVisitor>
	bool fg_VisitType(tf_CVisitor &&_Visitor, uint32 _TypeID)
	{
		switch (_TypeID)
		{
		case 0: _Visitor.template operator ()<TCIDToType<0>::CType>(); break;
		case 1: _Visitor.template operator ()<TCIDToType<1>::CType>(); break;
		case 2: _Visitor.template operator ()<TCIDToType<2>::CType>(); break;
		case 3: _Visitor.template operator ()<TCIDToType<3>::CType>(); break;
		case 4: _Visitor.template operator ()<TCIDToType<4>::CType>(); break;
		case 5: _Visitor.template operator ()<TCIDToType<5>::CType>(); break;
		case 6: _Visitor.template operator ()<TCIDToType<6>::CType>(); break;
		case 7: _Visitor.template operator ()<TCIDToType<7>::CType>(); break;
		case 8: _Visitor.template operator ()<TCIDToType<8>::CType>(); break;
			return false;
		}
		return true;
#undef DMibTemp_GenerateParam
	}
}

namespace NMib::NProcess
{
	DMibImpErrorClassImplement(CExceptionProcessProxyProtocol);

	struct CProxiedLaunchClient::CInternal
	{
		struct CLaunchState
		{
			CLaunchState(CProxiedLaunchClient::CInternal *_pClient, CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags);

			fp64 f_GetRunningTime() const;
			void f_ReportStateChange(NStorage::TCSharedPointer<CLaunchState> const &_pState, CProcessLaunchStateChangeVariant const &_State, fp64 _Time) const;
			void f_ReportLaunchFailed(NStorage::TCSharedPointer<CLaunchState> const &_pState, NStr::CStr const &_ErrorStr) const;
			void f_ReportOutput(NStorage::TCSharedPointer<CLaunchState> const &_pState, EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output) const;

			uint64 m_LaunchID;
			CProcessLaunchParams m_Params;
			EProcessLaunchCloseFlag m_DestructFlags;
			CProxiedLaunchClient::CInternal *m_pClient;
			NAtomic::TCAtomic<smint> m_bOpen;
			NAtomic::TCAtomic<smint> m_bIsRunning;
			mutable NThread::CMutual m_RunningTimeLock;
			NTime::CStopwatch m_RunningTime;
			NThread::CEvent m_FinishedEvent;
		};

		struct CLaunch
		{
			NStorage::TCSharedPointer<CLaunchState> m_pState;
		};

		struct CVirtualProcessLaunch_Client : public CVirtualProcessLaunch
		{
			CVirtualProcessLaunch_Client(CProxiedLaunchClient::CInternal *_pClient, CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags);
			virtual ~CVirtualProcessLaunch_Client();
			virtual EProcessLaunchCloseFlag f_GetCloseFlags() const override;
			virtual void f_Close(EProcessLaunchCloseFlag _CloseFlags) override;
			virtual void f_StopProcess() const override;
			virtual bool f_IsOpen() const override;
			virtual bool f_IsRunning() const override;
			virtual void f_SendStdIn(NMib::NStr::CStrIO const &_Data) const override;
			virtual void f_CloseStdIn() const override;
			virtual fp64 f_GetRunningTime() const override;

		private:
			friend struct CBuildServer;

			NStorage::TCSharedPointer<CLaunchState> mp_pState;
		};

		CInternal(NMib::NProcess::CProcessLaunchParams const &_ServerLaunchParams, NFunction::TCFunction<void (NStr::CStr const &_Error)> const &_fOnError);
		~CInternal();

		uint64 f_NewLaunchID();
		void f_SetError(NStr::CStr const &_Error);
		NStr::CStr f_GetError() const;
		void f_Dispatch(NFunction::TCFunction<void ()> const &_fToDispatch);
		void f_SendPacket(NContainer::CByteVector const &_Data, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError);
		void f_ReceivePacket(NStr::CStr const &_Packet);
		void f_ReceiveData(NStr::CStr const &_Data);
		void f_AddLaunchState(uint64 _LaunchID, NStorage::TCSharedPointer<CLaunchState> const &_pState);
		void f_RemoveLaunchState(uint64 _LaunchID);
		NStorage::TCSharedPointer<CLaunchState> f_GetLaunchState(uint64 _LaunchID);

		template <typename tf_CMessage>
		void f_SendMessageAsync(tf_CMessage const &_Message, NFunction::TCFunction<void (NConcurrency::TCAsyncResult<typename tf_CMessage::CResponse> const &_Result)> const &_fResponse);

		NStorage::TCUniquePointer<NMib::NProcess::CProcessLaunch> m_pServer;
		NThread::CEvent m_ServerExited;

		NStorage::TCUniquePointer<NThread::CThreadObject> m_pThreadObject;
		NThread::CMutual m_ThreadLock;
		NContainer::TCThreadSafeQueue<NFunction::TCFunction<void ()>> m_DispatchQueue;

		NAtomic::TCAtomic<smint> m_MessageID;

		NAtomic::TCAtomic<smint> m_NextSlaveLaunchID;

		mutable NThread::CMutual m_ErrorLock;
		NStr::CStr m_StdErr;
		NStr::CStr m_Error;

		NThread::CMutual m_ReceiveDataLock;
		NStr::CStr m_BufferedData;

		NThread::CMutual m_MessageHandlerLock;
		NContainer::TCMap<uint32, NFunction::TCFunction<void (NStream::TCBinaryStreamMemoryPtr<> &_Stream)>> m_MessageHandlers;

		bool m_bLaunched = false;
		NStr::CStr m_BufferedSendData;
		NContainer::TCVector<NFunction::TCFunction<void (NStr::CStr const &_Error)>> m_BufferedSendErrors;

		NStr::CStr m_ErrorData;

		NFunction::TCFunction<void (NStr::CStr const &_Error)> m_fOnError;

		NThread::CMutual m_LaunchStatesLock;
		NContainer::TCMap<uint64, CLaunch> m_LaunchStates;

	private:
		void fp_Send(NContainer::CByteVector &&_Packet, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError);
	};

	CProxiedLaunchClient::CInternal::CInternal(NMib::NProcess::CProcessLaunchParams const &_ServerLaunchParams, NFunction::TCFunction<void (NStr::CStr const &_Error)> const &_fOnError)
		: m_fOnError(_fOnError)
	{
		{
			DMibLock(m_ThreadLock);
			m_pThreadObject = NThread::CThreadObject::fs_StartThread
				(
					[this](NThread::CThreadObject *_pThread) -> aint
					{
						while (_pThread->f_GetState() != NThread::EThreadState_EventWantQuit)
						{
							while (auto ToDispatch = m_DispatchQueue.f_Pop())
								(*ToDispatch)();

							_pThread->m_EventWantQuit.f_Wait();
						}

						return 0;
					}
					, "Process launch proxy client"
				)
			;
		}

		NMib::NProcess::CProcessLaunchParams LaunchParams = _ServerLaunchParams;

		LaunchParams.m_bSeparateStdErr = true;
		LaunchParams.m_bThreaded = true;
		LaunchParams.m_Environment["MalterlibDisableStdErrLog"] = "true";
		LaunchParams.m_bMergeEnvironment = 1;

		LaunchParams.m_fOnStateChange = [this](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
			{
				switch (_State.f_GetTypeID())
				{
				case EProcessLaunchState_Launched:
					{
						if (!m_BufferedSendData.f_IsEmpty())
						{
							try
							{
								m_pServer->f_SendStdIn(fg_Move(m_BufferedSendData));
							}
							catch (NException::CException const &_Exception)
							{
								NStr::CStr Error = _Exception.f_GetErrorStr();
								for (auto iErrorHandler = m_BufferedSendErrors.f_GetIterator(); iErrorHandler; ++iErrorHandler)
									(*iErrorHandler)(Error);
							}

							m_BufferedSendErrors.f_Clear();
						}

						m_bLaunched = true;
					}
					break;
				case EProcessLaunchState_LaunchFailed:
					{
						f_SetError(_State.f_Get<EProcessLaunchState_LaunchFailed>());
						m_ServerExited.f_SetSignaled();
					}
					break;
				case EProcessLaunchState_Exited:
					{
						uint32 ExitCode = _State.f_Get<EProcessLaunchState_Exited>();
						if (ExitCode != 0 || !m_StdErr.f_IsEmpty())
							f_SetError(NStr::CStr::CFormat("The proxy server has exited with exit code {}: {}") << ExitCode << (m_StdErr + m_ErrorData + m_BufferedData));

						m_ServerExited.f_SetSignaled();
					}
					break;
				}
			}
		;

		LaunchParams.m_fOnOutput = [this](EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
			{
				if (_OutputType == EProcessLaunchOutputType_StdOut)
					f_ReceiveData(_Output);
				else
					m_StdErr += _Output;
			}
		;

		LaunchParams.m_fDispatcher = [this](NFunction::TCFunction<void ()> const &_fFunctor)
			{
				f_Dispatch(_fFunctor);
			}
		;

		m_pServer = fg_Construct(LaunchParams, NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcess | NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);

		NPrivate::CConnect Connect;

		f_SendMessageAsync
			(
				Connect
				, [this](NConcurrency::TCAsyncResult<NPrivate::CConnect::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						f_SetError(_Exception.f_GetErrorStr());
					}
				}
			)
		;
	}

	CProxiedLaunchClient::CInternal::~CInternal()
	{
		NPrivate::CDisconnect Disconnect;

		f_SendMessageAsync
			(
				Disconnect
				, [this](NConcurrency::TCAsyncResult<NPrivate::CDisconnect::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						f_SetError(_Exception.f_GetErrorStr());
					}
				}
			)
		;

		// Timeout after 5 seconds
		if (m_pServer)
		{
			if (m_ServerExited.f_WaitTimeout(5.0))
				m_pServer->f_Close(NMib::NProcess::EProcessLaunchCloseFlag_TerminateProcess | NMib::NProcess::EProcessLaunchCloseFlag_BlockOnExit);

			m_pServer.f_Clear();
		}
		{
			DMibLock(m_ThreadLock);
			m_pThreadObject.f_Clear();
		}
	}

	uint64 CProxiedLaunchClient::CInternal::f_NewLaunchID()
	{
		return ++m_NextSlaveLaunchID;
	}

	void CProxiedLaunchClient::CInternal::f_SetError(NStr::CStr const &_Error)
	{
		DMibLock(m_ErrorLock);
		if (m_Error.f_IsEmpty())
		{
			m_Error = _Error;
			DMibLock(m_LaunchStatesLock);
			for (auto iLaunch = m_LaunchStates.f_GetIterator(); iLaunch; ++iLaunch)
			{
				auto pState = iLaunch->m_pState;

				if (pState->m_bIsRunning.f_Exchange(false))
				{
					CProcessLaunchStateChangeVariant Variant = _Error;
					pState->f_ReportStateChange(pState, Variant, 0.0);
					pState->m_FinishedEvent.f_SetSignaled();
				}
			}
			if (m_fOnError)
				m_fOnError(_Error);
		}
	}

	NStr::CStr CProxiedLaunchClient::CInternal::f_GetError() const
	{
		DMibLock(m_ErrorLock);
		return m_Error;
	}

	void CProxiedLaunchClient::CInternal::f_Dispatch(NFunction::TCFunction<void ()> const &_fToDispatch)
	{
		m_DispatchQueue.f_Push(_fToDispatch);
		{
			DMibLock(m_ThreadLock);
			m_pThreadObject->m_EventWantQuit.f_Signal();
		}
	}

	void CProxiedLaunchClient::CInternal::f_SendPacket(NContainer::CByteVector const &_Data, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError)
	{
		NStr::CStr Base64Data = NEncoding::fg_Base64Encode(_Data);
		Base64Data += "\n";

		f_Dispatch
			(
				[Base64Data, this, _fOnError]()
				{
					auto Error = f_GetError();
					if (!Error.f_IsEmpty())
					{
						if (_fOnError)
							_fOnError(Error);
						return;
					}

					if (m_bLaunched)
					{
						try
						{
							m_pServer->f_SendStdIn(Base64Data);
						}
						catch (NException::CException const &_Exception)
						{
							if (_fOnError)
								_fOnError(_Exception.f_GetErrorStr());
						}
					}
					else
					{
						m_BufferedSendData += Base64Data;
						m_BufferedSendErrors.f_Insert(_fOnError);
					}
				}
			)
		;
	}

	void CProxiedLaunchClient::CInternal::f_ReceiveData(NStr::CStr const &_Data)
	{
		DMibLock(m_ReceiveDataLock);
		auto pParse = _Data.f_GetStr();

		while (*pParse)
		{
			auto pStart = pParse;
			NStr::fg_ParseToEndOfLine(pParse);
			if (pParse != pStart)
				m_BufferedData += NStr::CStr(pStart, pParse - pStart);
			if (*pParse == '\n' || *pParse == '\r')
			{
				f_ReceivePacket(m_BufferedData);
				m_BufferedData.f_Clear();
				NStr::fg_ParseEndOfLine(pParse);
			}
		}
	}

	void CProxiedLaunchClient::CInternal::f_AddLaunchState(uint64 _LaunchID, NStorage::TCSharedPointer<CLaunchState> const &_pState)
	{
		DMibLock(m_LaunchStatesLock);
		auto &Launch = m_LaunchStates[_LaunchID];
		Launch.m_pState = _pState;
	}

	void CProxiedLaunchClient::CInternal::f_RemoveLaunchState(uint64 _LaunchID)
	{
		DMibLock(m_LaunchStatesLock);
		auto *pSlave = m_LaunchStates.f_FindEqual(_LaunchID);
		if (pSlave)
			m_LaunchStates.f_Remove(pSlave);
	}

	NStorage::TCSharedPointer<CProxiedLaunchClient::CInternal::CLaunchState> CProxiedLaunchClient::CInternal::f_GetLaunchState(uint64 _LaunchID)
	{
		DMibLock(m_LaunchStatesLock);
		auto *pState = m_LaunchStates.f_FindEqual(_LaunchID);
		if (pState)
			return pState->m_pState;
		return nullptr;
	}

	void CProxiedLaunchClient::CInternal::fp_Send(NContainer::CByteVector &&_Packet, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError)
	{
		f_SendPacket(_Packet, fg_Move(_fOnError));
	}

	CProxiedLaunchClient::CProxiedLaunchClient(NMib::NProcess::CProcessLaunchParams const &_ServerLaunchParams, NFunction::TCFunction<void (NStr::CStr const &_Error)> const &_fOnError)
	{
		mp_pInternal = fg_Construct(_ServerLaunchParams, _fOnError);
	}

	CProxiedLaunchClient::~CProxiedLaunchClient()
	{
		mp_pInternal.f_Clear();
	}

	FVirtualProcessLaunchFactory CProxiedLaunchClient::f_GetFactory()
	{
		return
			[this](CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags) -> NStorage::TCUniquePointer<CVirtualProcessLaunch>
			{
				CProcessLaunchParams Params = _Params;
				Params.m_bThreaded = true;
				return fg_Construct<CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client>(mp_pInternal.f_Get(), Params, _DestructFlags);
			}
		;
	}

	struct CProxiedLaunchServer::CInternal
	{
		struct CLaunchState
		{
			struct CServerReference
			{
				CServerReference(NMib::NThread::CMutualManyRead &_Lock, CProxiedLaunchServer::CInternal * const &_pServer);
				CServerReference(CServerReference &&_Ref);

				CProxiedLaunchServer::CInternal *f_GetServer() const;

			private:
				NMib::NThread::TCMovableScopeLockRead<NMib::NThread::CMutualManyRead> mp_Lock;
				CProxiedLaunchServer::CInternal *mp_pServer;
			};

			CLaunchState(CProxiedLaunchServer::CInternal *_pServer, uint64 _LaunchID, EProcessLaunchCloseFlag _DestructFlags);

			void f_SetServer(CProxiedLaunchServer::CInternal *_pServer);
			CServerReference f_GetServer() const;
			void f_ReportLaunchFailed(NStr::CStr const &_Error) const;
			void f_SendStdOutput(EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output);

			NStorage::CIntrusiveRefCount m_RefCount;

			uint64 m_LaunchID;
			EProcessLaunchCloseFlag m_DestructFlags;

			NStorage::TCUniquePointer<CProcessLaunch> m_pLaunch;

		private:
			mutable NMib::NThread::CMutualManyRead mp_ServerLock;
			CProxiedLaunchServer::CInternal *mp_pServer;
		};

		CInternal();
		~CInternal();

		void f_ClearLaunches();
		void f_SendPacket(NContainer::CByteVector const &_Data);

		template <typename tf_CMessage>
		void f_SendMessageAsync(tf_CMessage const &_Message, NFunction::TCFunction<void (NConcurrency::TCAsyncResult<typename tf_CMessage::CResponse> const &_Result)> const &_fResponse);

		template <typename tf_CMessage>
		void f_SendNotification(tf_CMessage const &_Message);

		void f_AddLaunchState(uint64 _LaunchID, NStorage::TCSharedPointer<CLaunchState> const &_pState);
		void f_RemoveLaunchState(uint64 _LaunchID);
		NStorage::TCSharedPointer<CLaunchState> f_GetLaunchState(uint64 _LaunchID);

		void f_ReceivePacket(NStr::CStr const &_Packet);
		void f_ReceiveData(NStr::CStr const &_Data);
		void f_Dispatch(NFunction::TCFunctionMovable<void ()> &&_fToDispatch);
		void f_Init();

		NThread::CEvent m_DisconnectEvent;
		NStorage::TCUniquePointer<NThread::CThreadObject> m_pThreadObject;
		NThread::CMutual m_ThreadLock;

		NAtomic::TCAtomic<smint> m_MessageID;

		NThread::CMutual m_LaunchStatesLock;
		NContainer::TCMap<uint64, NStorage::TCSharedPointer<CLaunchState>> m_LaunchStates;

		NThread::CMutual m_MessageHandlerLock;
		NContainer::TCMap<uint32, NFunction::TCFunction<void (NStream::TCBinaryStreamMemoryPtr<> &_Stream)>> m_MessageHandlers;

		NStr::CStr m_BufferedData;

		NContainer::TCThreadSafeQueue<NFunction::TCFunctionMovable<void ()>> m_DispatchQueue;

		NThread::CMutual m_SendLock; // The launch threads and the dispatch thread send packets, which must not interleave

	private:
		static bool fsp_IsNotificationReply(NStr::CStr const &_Packet);
		void fp_Send(NContainer::CByteVector &&_Packet, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError);
	};

	// The launch threads use the server while the dispatch thread can detach it, so the pointer is read only once the lock is held
	CProxiedLaunchServer::CInternal::CLaunchState::CServerReference::CServerReference(NMib::NThread::CMutualManyRead &_Lock, CProxiedLaunchServer::CInternal * const &_pServer)
		: mp_Lock(_Lock)
		, mp_pServer(_pServer)
	{
	}

	CProxiedLaunchServer::CInternal::CLaunchState::CServerReference::CServerReference(CServerReference &&_Ref)
		: mp_pServer(_Ref.mp_pServer)
		, mp_Lock(fg_Move(_Ref.mp_Lock))
	{
		_Ref.mp_pServer = nullptr;
	}

	CProxiedLaunchServer::CInternal *CProxiedLaunchServer::CInternal::CLaunchState::CServerReference::f_GetServer() const
	{
		return mp_pServer;
	}

	void CProxiedLaunchServer::CInternal::CLaunchState::f_SetServer(CProxiedLaunchServer::CInternal *_pServer)
	{
		DMibLock(mp_ServerLock);
		mp_pServer = _pServer;
	}

	CProxiedLaunchServer::CInternal::CLaunchState::CServerReference CProxiedLaunchServer::CInternal::CLaunchState::f_GetServer() const
	{
		return CServerReference(mp_ServerLock, mp_pServer);
	}

	CProxiedLaunchServer::CInternal::CInternal()
	{
	}

	// The dispatch thread is joined without m_ThreadLock: a launch thread that reports an exit holds its launch state while it dispatches the
	// cleanup, and the dispatch thread waits for that state as it clears the launches. A cleanup dispatched after the thread has ended stays queued,
	// and f_ClearLaunches here clears the launch instead.
	CProxiedLaunchServer::CInternal::~CInternal()
	{
		NStorage::TCUniquePointer<NThread::CThreadObject> pThreadObject;
		{
			DMibLock(m_ThreadLock);
			pThreadObject = fg_Move(m_pThreadObject);
		}
		pThreadObject.f_Clear();

		f_ClearLaunches();
	}

	void CProxiedLaunchServer::CInternal::f_ClearLaunches()
	{
		DMibLock(m_LaunchStatesLock);
		for (auto iState = m_LaunchStates.f_GetIterator(); iState; ++iState)
		{
			(*iState)->f_SetServer(nullptr);
			if ((*iState)->m_pLaunch)
			{
				// Without a client every launch is terminated, and the tree of one whose client asked for that
				auto Termination
					= ((*iState)->m_DestructFlags & EProcessLaunchCloseFlag_TerminateProcessTree) ? EProcessLaunchCloseFlag_TerminateProcessTree : EProcessLaunchCloseFlag_TerminateProcess
				;
				(*iState)->m_pLaunch->f_Close(EProcessLaunchCloseFlag_BlockOnExit | Termination);
				(*iState)->m_pLaunch.f_Clear();
			}
		}
	}

	void CProxiedLaunchServer::CInternal::f_SendPacket(NContainer::CByteVector const &_Data)
	{
		NStr::CStr Base64Data = NEncoding::fg_Base64Encode(_Data);
		Base64Data += "\n";

		DMibLock(m_SendLock);
		NSys::fg_ConsoleOutputRaw(Base64Data);
	}

	void CProxiedLaunchServer::CInternal::f_AddLaunchState(uint64 _LaunchID, NStorage::TCSharedPointer<CLaunchState> const &_pState)
	{
		DMibLock(m_LaunchStatesLock);
		m_LaunchStates[_LaunchID] = _pState;
	}

	void CProxiedLaunchServer::CInternal::f_RemoveLaunchState(uint64 _LaunchID)
	{
		DMibLock(m_LaunchStatesLock);
		auto *pState = m_LaunchStates.f_FindEqual(_LaunchID);
		if (pState)
		{
			(*pState)->f_SetServer(nullptr);
			if ((*pState)->m_pLaunch)
			{
				(*pState)->m_pLaunch->f_Close(EProcessLaunchCloseFlag_BlockOnExit | EProcessLaunchCloseFlag_TerminateProcess);
				(*pState)->m_pLaunch = nullptr;
			}
			m_LaunchStates.f_Remove(_LaunchID);
		}
	}

	NStorage::TCSharedPointer<CProxiedLaunchServer::CInternal::CLaunchState> CProxiedLaunchServer::CInternal::f_GetLaunchState(uint64 _LaunchID)
	{
		DMibLock(m_LaunchStatesLock);
		auto *pState = m_LaunchStates.f_FindEqual(_LaunchID);
		if (pState)
			return *pState;
		return nullptr;
	}

	void CProxiedLaunchServer::CInternal::f_ReceiveData(NStr::CStr const &_Data)
	{
		auto pParse = _Data.f_GetStr();

		while (*pParse)
		{
			auto pStart = pParse;
			NStr::fg_ParseToEndOfLine(pParse);
			if (pParse != pStart)
				m_BufferedData += NStr::CStr(pStart, pParse - pStart);
			if (*pParse == '\n' || *pParse == '\r')
			{
				if (!fsp_IsNotificationReply(m_BufferedData))
				{
					f_Dispatch
						(
							[this, Packet = fg_Move(m_BufferedData)]
							{
								f_ReceivePacket(Packet);
							}
						)
					;
				}
				m_BufferedData.f_Clear();
				NStr::fg_ParseEndOfLine(pParse);
			}
		}
	}

	// Clients before EProtocolVersion_OutputNotifications reply to the output notifications. The replies are dropped as they are read, as the
	// dispatch thread can wait in a stdin write for as long as the process writes output. A packet that can't be decoded is left to the dispatch
	// thread, which reports it.
	bool CProxiedLaunchServer::CInternal::fsp_IsNotificationReply(NStr::CStr const &_Packet)
	{
		NContainer::CByteVector Header;
		try
		{
			NEncoding::fg_Base64Decode(_Packet.f_Left(8), Header);
		}
		catch (NException::CException const &)
		{
			return false;
		}

		// Not reply and the message ID
		if (Header.f_GetLen() < 5)
			return false;

		return Header[0] != 0 && Header[1] == 0 && Header[2] == 0 && Header[3] == 0 && Header[4] == 0;
	}

	void CProxiedLaunchServer::CInternal::f_Dispatch(NFunction::TCFunctionMovable<void ()> &&_fToDispatch)
	{
		m_DispatchQueue.f_Push(fg_Move(_fToDispatch));
		{
			DMibLock(m_ThreadLock);
			if (m_pThreadObject)
				m_pThreadObject->m_EventWantQuit.f_Signal();
		}
	}

	void CProxiedLaunchServer::CInternal::f_Init()
	{
		DMibLock(m_ThreadLock);
		m_pThreadObject = NThread::CThreadObject::fs_StartThread
			(
				[this](NThread::CThreadObject *_pThread) -> aint
				{
					// The input is split into packets on the reader thread, which dispatches them to this thread, so replies that the server ignores
					// don't wait for it
					CStdInReaderParams Params = CStdInReaderParams::fs_Create
						(
							[this](EStdInReaderOutputType _Type, NMib::NStr::CStr const &_Input)
							{
								if (_Type == EStdInReaderOutputType_StdIn)
									f_ReceiveData(_Input);
								else if (_Type == EStdInReaderOutputType_GeneralError)
								{
									// After the packets that came before it
									f_Dispatch
										(
											[this]
											{
												m_DisconnectEvent.f_SetSignaled();
											}
										)
									;
								}
							}
							, EStdInReaderFlag_Exclusive
						)
					;

					CStdInReader Reader(fg_Move(Params));

					while (_pThread->f_GetState() != NThread::EThreadState_EventWantQuit)
					{
						while (auto ToDispatch = m_DispatchQueue.f_Pop())
							(*ToDispatch)();
						_pThread->m_EventWantQuit.f_Wait();
					}

					f_ClearLaunches();

					return 0;
				}
				, "Process launch proxy server"
			)
		;
	}

	void CProxiedLaunchServer::CInternal::fp_Send(NContainer::CByteVector &&_Packet, NFunction::TCFunction<void (NStr::CStr const &_Error)> &&_fOnError)
	{
		f_SendPacket(_Packet);
	}

	CProxiedLaunchServer::CProxiedLaunchServer()
	{
		mp_pInternal = fg_Construct();
		mp_pInternal->f_Init();
	}

	CProxiedLaunchServer::~CProxiedLaunchServer()
	{
		mp_pInternal->m_DisconnectEvent.f_Wait();

		mp_pInternal.f_Clear();
	}

	namespace NPrivate
	{
		void CConnect::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CConnect::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			CResponse Response;
			_fOnResponse(Response);
		}

		void CDisconnect::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CDisconnect::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			CResponse Response;
			_fOnResponse(Response);
			_pServer->m_DisconnectEvent.f_SetSignaled();
		}

		void CProcessLaunch_Launch::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CProcessLaunch_Launch::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			NStorage::TCSharedPointer<CProxiedLaunchServer::CInternal::CLaunchState> pState = fg_Construct(_pServer, mp_LaunchID, mp_DestructFlags);

			NStorage::TCSharedPointer<COnScopeExitShared> pCleanupLaunch = fg_Construct();

			// The callbacks run on the launch thread, which sends the output to the client itself. So a client that reads slowly makes the process
			// wait in its writes, and a stdin write that waits for the process on the dispatch thread doesn't hold up its output.
			auto Params = mp_Params;
			Params.m_fOnStateChange = [pState, pCleanupLaunch](CProcessLaunchStateChangeVariant const &_State, fp64 _TimeSinceStart)
				{
					CProcessLaunch_StateChange Message(pState->m_LaunchID, _State, _TimeSinceStart);

					auto pState2 = pState;
					auto Server = pState->f_GetServer();
					if (Server.f_GetServer())
					{
						switch (_State.f_GetTypeID())
						{
						case EProcessLaunchState_Launched: break;
						case EProcessLaunchState_LaunchFailed:
						case EProcessLaunchState_Exited:
							// Clear out any references to lambdas, on the dispatch thread as the launch can't be destroyed from its own thread. It is queued
							// before the client hears of the end, so the requests the client sends after that find no launch to stop.
							Server.f_GetServer()->f_Dispatch
								(
									[pState]
									{
										pState->m_pLaunch.f_Clear();
									}
								)
							;
							break;
						}

						Server.f_GetServer()->f_SendMessageAsync
							(
								Message
								, [pState2](NConcurrency::TCAsyncResult<CProcessLaunch_StateChange::CResponse> const &_Result)
								{
									if (!_Result)
									{
										auto Server = pState2->f_GetServer();
										pState2->m_pLaunch.f_Clear();
										if (Server.f_GetServer())
											Server.f_GetServer()->f_RemoveLaunchState(pState2->m_LaunchID);
									}
								}
							)
						;
					}
				}
			;

			Params.m_fOnOutput = [pState](EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
				{
					pState->f_SendStdOutput(_OutputType, _Output);
				}
			;

			// Stdout and stderr are sent as read
			Params.m_fOnOutputBinary = [pState](EProcessLaunchOutputType _OutputType, NContainer::CIOByteVector const &_Output)
				{
					pState->f_SendStdOutput(_OutputType, NStr::CStr(NStr::CAllowNUL(), (ch8 const *)_Output.f_GetArray(), _Output.f_GetLen()));
				}
			;

			_pServer->f_AddLaunchState(pState->m_LaunchID, pState);

			// The packets are handled in order on the dispatch thread, so the launch is constructed here for the requests that the client sends right
			// after the launch, such as a stop or a close, to find it
			pState->m_pLaunch = fg_Construct(Params, pState->m_DestructFlags);
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_StateChange::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			auto pState = _pClient->f_GetLaunchState(mp_LaunchID);

			if (pState)
			{
				CProcessLaunchStateChangeVariant Variant;
				bool bFinished = false;
				bool bReportChange = true;
				switch (mp_State.f_GetTypeID())
				{
				case EProcessLaunchState_Launched:
					{
						Variant = (void *)nullptr;
					}
					break;
				case EProcessLaunchState_LaunchFailed:
					{
						bReportChange = pState->m_bIsRunning.f_Exchange(false);
						bFinished = true;
						Variant = mp_State.f_Get<EProcessLaunchState_LaunchFailed>();
					}
					break;
				case EProcessLaunchState_Exited:
					{
						bReportChange = pState->m_bIsRunning.f_Exchange(false);
						bFinished = true;
						Variant = mp_State.f_Get<EProcessLaunchState_Exited>();
					}
					break;
				}

				if (bReportChange)
				{
					pState->f_ReportStateChange(pState, Variant, mp_TimeSinceStart);
					if (bFinished)
						pState->m_FinishedEvent.f_SetSignaled();
				}
			}
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_StateChange::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on server");
		}

		void CProcessLaunch_Output::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			auto pState = _pClient->f_GetLaunchState(mp_LaunchID);

			if (pState)
				pState->f_ReportOutput(pState, mp_OutputType, mp_Output);

			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_Output::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on server");
		}

		void CProcessLaunch_Input::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CProcessLaunch_Input::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			// The write waits until the process reads its stdin. The output of the launch doesn't go through this thread, so the process can get to
			// reading its stdin. Stdin sent before the launch has started its process is dropped, as a native launch drops it, so callers send it
			// once the launch reports EProcessLaunchState_Launched, as CProcessLaunchActor::f_LaunchSimple does.
			auto pState = _pServer->f_GetLaunchState(mp_LaunchID);
			if (pState && pState->m_pLaunch && pState->m_pLaunch->f_IsOpen())
				pState->m_pLaunch->f_SendStdIn(this->mp_Input);
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_CloseInput::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CProcessLaunch_CloseInput::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			auto pState = _pServer->f_GetLaunchState(mp_LaunchID);
			if (pState && pState->m_pLaunch && pState->m_pLaunch->f_IsOpen())
				pState->m_pLaunch->f_CloseStdIn();
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_Close::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CProcessLaunch_Close::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			auto pState = _pServer->f_GetLaunchState(mp_LaunchID);
			if (pState && pState->m_pLaunch && pState->m_pLaunch->f_IsOpen())
				pState->m_pLaunch->f_Close(this->mp_CloseFlag);
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		void CProcessLaunch_Stop::f_HandleMessage(CProxiedLaunchClient::CInternal *_pClient, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			DMibErrorProcessProxyProtocol("Not valid on client");
		}

		void CProcessLaunch_Stop::f_HandleMessage(CProxiedLaunchServer::CInternal *_pServer, NFunction::TCFunction<void (CResponse &_Response)> const &_fOnResponse)
		{
			// The reply can't carry an error, so a stop that fails is reported to the client as output of the launch, as the client reports a failed
			// request. The dispatch thread serves the other launches as well. A stop that fails while the process exits can reach the client after the
			// exit, which drops it: the exit is what the stop asked for. A stop that fails while the process keeps running is reported before its exit.
			auto pState = _pServer->f_GetLaunchState(mp_LaunchID);
			if (pState && pState->m_pLaunch && pState->m_pLaunch->f_IsOpen())
			{
				try
				{
					pState->m_pLaunch->f_StopProcess();
				}
				catch (NException::CException const &_Exception)
				{
					pState->f_SendStdOutput(EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("error: {}" DMibNewLine) << _Exception.f_GetErrorStr());
				}
			}
			CResponse Reponse;
			_fOnResponse(Reponse);
		}

		struct CHandleMessageVisitor
		{
			CHandleMessageVisitor
				(
					CProxiedLaunchClient::CInternal *_pClient
					, NStream::TCBinaryStreamMemoryPtr<> &_Stream
					, uint32 _MessageID
					, NFunction::TCFunction<void (NContainer::CByteVector &&_SendReply)> &&_fOnReply
				)
			;

			CHandleMessageVisitor
				(
					CProxiedLaunchServer::CInternal *_pServer
					, NStream::TCBinaryStreamMemoryPtr<> &_Stream
					, uint32 _MessageID
					, NFunction::TCFunction<void (NContainer::CByteVector &&_SendReply)> &&_fOnReply
				)
			;

			template <typename tf_CType>
			void operator () ();

			CProxiedLaunchClient::CInternal *m_pClient;
			CProxiedLaunchServer::CInternal *m_pServer;

			NStream::TCBinaryStreamMemoryPtr<> &m_Stream;
			NFunction::TCFunction<void (NContainer::CByteVector &&_SendReply)> m_fOnReply;

			uint32 m_MessageID;
		};

		CHandleMessageVisitor::CHandleMessageVisitor
			(
				CProxiedLaunchClient::CInternal *_pClient
				, NStream::TCBinaryStreamMemoryPtr<> &_Stream
				, uint32 _MessageID
				, NFunction::TCFunction<void (NContainer::CByteVector &&_SendReply)> &&_fOnReply
			)
			: m_pClient(_pClient)
			, m_pServer(nullptr)
			, m_Stream(_Stream)
			, m_MessageID(_MessageID)
			, m_fOnReply(fg_Move(_fOnReply))
		{
		}

		CHandleMessageVisitor::CHandleMessageVisitor
			(
				CProxiedLaunchServer::CInternal *_pServer
				, NStream::TCBinaryStreamMemoryPtr<> &_Stream
				, uint32 _MessageID
				, NFunction::TCFunction<void (NContainer::CByteVector &&_SendReply)> &&_fOnReply
			)
			: m_pClient(nullptr)
			, m_pServer(_pServer)
			, m_Stream(_Stream)
			, m_MessageID(_MessageID)
			, m_fOnReply(fg_Move(_fOnReply))
		{
		}

		template <typename tf_CType>
		void CHandleMessageVisitor::operator () ()
		{
			tf_CType Message;

			try
			{
				m_Stream >> Message;
			}
			catch (NException::CException const &_Error)
			{
				DMibErrorProcessProxyProtocol(_Error.f_GetErrorStr());
			}
			auto fOnReply = fg_Move(m_fOnReply);
			auto MessageID = m_MessageID;
			if (m_pServer)
			{
				Message.f_HandleMessage
					(
						m_pServer
						, [fOnReply, MessageID](typename tf_CType::CResponse const &_Response)
						{
							NStream::TCBinaryStreamMemory<> Stream;
							Stream << uint8(1); // Reply
							Stream << MessageID;
							Stream << _Response;

							fOnReply(Stream.f_MoveVectorOptimized());
						}
					)
				;
			}
			else
			{
				Message.f_HandleMessage
					(
						m_pClient
						, [fOnReply, MessageID](typename tf_CType::CResponse const &_Response)
						{
							NStream::TCBinaryStreamMemory<> Stream;
							Stream << uint8(1); // Reply
							Stream << MessageID;
							Stream << _Response;

							fOnReply(Stream.f_MoveVectorOptimized());
						}
					)
				;
			}
		}
	}

	CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::CVirtualProcessLaunch_Client
		(
			CProxiedLaunchClient::CInternal *_pClient
			, CProcessLaunchParams const &_Params
			, EProcessLaunchCloseFlag _DestructFlags
		)
		: mp_pState(fg_Construct(_pClient, _Params, _DestructFlags))
	{
		_pClient->f_AddLaunchState(mp_pState->m_LaunchID, mp_pState);

		EProcessLaunchCloseFlag RemoteCloseFlags = _DestructFlags & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree);

		NStorage::TCSharedPointer<CLaunchState> pState = mp_pState;
		NPrivate::CProcessLaunch_Launch Launch(_Params, RemoteCloseFlags, mp_pState->m_LaunchID);
		mp_pState->m_RunningTime.f_Start();
		mp_pState->m_bOpen.f_Exchange(true);
		mp_pState->m_bIsRunning.f_Exchange(true);
		_pClient->f_SendMessageAsync
			(
				Launch
				, [pState](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_Launch::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						if (pState->m_bIsRunning.f_Exchange(false))
						{
							pState->f_ReportLaunchFailed(pState, _Exception.f_GetErrorStr());
							pState->m_FinishedEvent.f_SetSignaled();
						}
					}
				}
			)
		;
	}

	CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::~CVirtualProcessLaunch_Client()
	{
		f_Close(mp_pState->m_DestructFlags);
	}

	EProcessLaunchCloseFlag CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_GetCloseFlags() const
	{
		return mp_pState->m_DestructFlags;
	}

	void CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_StopProcess() const
	{
		if (!mp_pState->m_bOpen.f_Load())
			return;

		NStorage::TCSharedPointer<CLaunchState> pState = mp_pState;

		NPrivate::CProcessLaunch_Stop Message(pState->m_LaunchID);
		pState->m_pClient->f_SendMessageAsync
			(
				Message
				, [pState](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_Stop::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						pState->f_ReportOutput(pState, EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("error: {}" DMibNewLine) << _Exception.f_GetErrorStr());
					}
				}
			)
		;
	}

	void CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_Close(EProcessLaunchCloseFlag _CloseFlags)
	{
		if (mp_pState->m_bOpen.f_Exchange(false))
		{
			NStorage::TCSharedPointer<CLaunchState> pState = mp_pState;

			if (_CloseFlags & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_StopProcess))
			{
				// We only need to send a message to remote if we need to terminate the process
				EProcessLaunchCloseFlag RemoteCloseFlags
					= _CloseFlags & (EProcessLaunchCloseFlag_TerminateProcess | EProcessLaunchCloseFlag_TerminateProcessTree | EProcessLaunchCloseFlag_StopProcess)
				;
				RemoteCloseFlags |= EProcessLaunchCloseFlag_LingerUntilDone;

				// Always linger on the remote side

				NPrivate::CProcessLaunch_Close Message(pState->m_LaunchID, RemoteCloseFlags);
				pState->m_pClient->f_SendMessageAsync
					(
						Message
						, [pState](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_Close::CResponse> const &_Response)
						{
							try
							{
								_Response.f_Get();
							}
							catch (NException::CException const &_Exception)
							{
								pState->f_ReportOutput(pState, EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("error: {}" DMibNewLine) << _Exception.f_GetErrorStr());
							}
						}
					)
				;
			}

			mp_pState->m_DestructFlags = _CloseFlags;

			if (_CloseFlags & EProcessLaunchCloseFlag_BlockOnExit)
				mp_pState->m_FinishedEvent.f_Wait();

			if (!(_CloseFlags & EProcessLaunchCloseFlag_LingerUntilDone))
				mp_pState->m_pClient->f_RemoveLaunchState(mp_pState->m_LaunchID);
		}
	}

	bool CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_IsOpen() const
	{
		return mp_pState->m_bOpen.f_Load();
	}

	bool CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_IsRunning() const
	{
		return mp_pState->m_bIsRunning.f_Load();
	}

	void CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_SendStdIn(NMib::NStr::CStrIO const &_Data) const
	{
		NStorage::TCSharedPointer<CLaunchState> pState = mp_pState;
		NPrivate::CProcessLaunch_Input Message(pState->m_LaunchID, _Data);
		pState->m_pClient->f_SendMessageAsync
			(
				Message
				, [pState](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_Input::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						pState->f_ReportOutput(pState, EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("error: {}" DMibNewLine) << _Exception.f_GetErrorStr());
					}
				}
			)
		;
	}

	void CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_CloseStdIn() const
	{
		NStorage::TCSharedPointer<CLaunchState> pState = mp_pState;
		NPrivate::CProcessLaunch_CloseInput Message(pState->m_LaunchID);
		pState->m_pClient->f_SendMessageAsync
			(
				Message
				, [pState](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_CloseInput::CResponse> const &_Response)
				{
					try
					{
						_Response.f_Get();
					}
					catch (NException::CException const &_Exception)
					{
						pState->f_ReportOutput(pState, EProcessLaunchOutputType_GeneralError, NStr::CStr::CFormat("error: {}" DMibNewLine) << _Exception.f_GetErrorStr());
					}
				}
			)
		;
	}

	fp64 CProxiedLaunchClient::CInternal::CVirtualProcessLaunch_Client::f_GetRunningTime() const
	{
		return mp_pState->f_GetRunningTime();
	}

	void CProxiedLaunchClient::CInternal::f_ReceivePacket(NStr::CStr const &_Packet)
	{
		NContainer::CByteVector Output;
		try
		{
			NEncoding::fg_Base64Decode(_Packet, Output);
		}
		catch (NException::CException const &)
		{
			m_ErrorData += _Packet;
			m_ErrorData += "\n";
			f_SetError("Unrecognized std output from proxy server: " + m_ErrorData);
			return;
		}
		NStream::TCBinaryStreamMemoryPtr<> Stream;
		Stream.f_OpenRead(Output);
		uint8 bIsReply;
		uint32 MessageID;
		try
		{
			Stream >> bIsReply;
			Stream >> MessageID;
		}
		catch (NException::CException const &_Exception)
		{
			m_ErrorData += _Packet;
			m_ErrorData += "\n";
			f_SetError(NStr::CStr::CFormat("Error reading packet ({}): {}") << _Exception.f_GetErrorStr() << m_ErrorData);
			return;
		}

		try
		{
			if (bIsReply)
			{
				NFunction::TCFunction<void (NStream::TCBinaryStreamMemoryPtr<> &_Stream)> fHandler;
				{
					DMibLock(m_MessageHandlerLock);
					auto *pHandler = m_MessageHandlers.f_FindEqual(MessageID);
					if (!pHandler)
						return;
					fHandler = fg_Move(*pHandler);
					m_MessageHandlers.f_Remove(MessageID);
				}
				fHandler(Stream);
			}
			else
			{
				uint32 MessageType;
				Stream >> MessageType;

				NPrivate::CHandleMessageVisitor Visitor
					(
						this
						, Stream
						, MessageID
						, [this, MessageID](NContainer::CByteVector &&_SendReply)
						{
							if (MessageID != 0) // Message ID 0 is a notification
								f_SendPacket(_SendReply, NFunction::TCFunction<void (NStr::CStr const &_Error)>());
						}
					)
				;

				if (!NPrivate::fg_VisitType(Visitor, MessageType))
				{
					m_ErrorData += _Packet;
					m_ErrorData += "\n";
					f_SetError(NStr::CStr::CFormat("Error reading packet (Unrecognized packet type): {}") << m_ErrorData);
					return;
				}
			}
		}
		catch (CExceptionProcessProxyProtocol const &_Exception)
		{
			m_ErrorData += _Packet;
			m_ErrorData += "\n";
			f_SetError(NStr::CStr::CFormat("Error reading packet ({}): {}") << _Exception.f_GetErrorStr() << m_ErrorData);
			return;
		}
	}

	void CProxiedLaunchServer::CInternal::f_ReceivePacket(NStr::CStr const &_Packet)
	{
		NContainer::CByteVector Output;
		NEncoding::fg_Base64Decode(_Packet, Output);
		NStream::TCBinaryStreamMemoryPtr<> Stream;
		Stream.f_OpenRead(Output);

		uint8 bIsReply;
		Stream >> bIsReply;

		uint32 MessageID;
		Stream >> MessageID;

		if (bIsReply)
		{
			NFunction::TCFunction<void (NStream::TCBinaryStreamMemoryPtr<> &_Stream)> fHandler;
			{
				DMibLock(m_MessageHandlerLock);
				auto *pHandler = m_MessageHandlers.f_FindEqual(MessageID);
				if (!pHandler)
					return;
				fHandler = fg_Move(*pHandler);
				m_MessageHandlers.f_Remove(MessageID);
			}
			fHandler(Stream);
		}
		else
		{
			uint32 MessageType;
			Stream >> MessageType;

			NPrivate::CHandleMessageVisitor Visitor
				(
					this
					, Stream
					, MessageID
					, [this](NContainer::CByteVector &&_SendReply)
					{
						f_SendPacket(_SendReply);
					}
				)
			;

			NPrivate::fg_VisitType(Visitor, MessageType);
		}
	}

	template <typename tf_CMessage>
	void CProxiedLaunchClient::CInternal::f_SendMessageAsync
		(
			tf_CMessage const &_Message
			, NFunction::TCFunction<void (NConcurrency::TCAsyncResult<typename tf_CMessage::CResponse> const &_Result)> const &_fResponse
		)
	{
		NStorage::TCSharedPointer<NAtomic::TCAtomic<smint>> pErrorHandled = fg_Construct();
		using CResponse = typename tf_CMessage::CResponse;
		auto ErrorScope = fg_OnScopeExit
			(
				[_fResponse, pErrorHandled]
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Response;
						Response.f_SetException(DMibImpExceptionInstance(CExceptionProcessProxyProtocol, "Failed to send message to proxy launch server"));
						_fResponse(Response);
					}
				}
			)
		;
		auto ErrorLambda = fg_LambdaMove(ErrorScope);

		uint32 MessageID = ++m_MessageID;
		NStream::TCBinaryStreamMemory<> Stream;
		Stream << uint8(0); // Not reply
		Stream << MessageID;
		uint32 TypeID = NPrivate::TCTypeToID<tf_CMessage>::mc_Value;
		Stream << TypeID;
		Stream << _Message;

		{
			DMibLock(m_MessageHandlerLock);
			m_MessageHandlers[MessageID] = [_fResponse, ErrorLambda, pErrorHandled](NStream::TCBinaryStreamMemoryPtr<> &_Stream)
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Result;
						try
						{
							CResponse Response;
							_Stream >> Response;
							Result.f_SetResult(fg_Move(Response));
						}
						catch (...)
						{
							Result.f_SetCurrentException();
						}
						(*ErrorLambda).f_Clear();
						_fResponse(Result);
					}
				}
			;
		}

		NContainer::CByteVector ToSend = Stream.f_MoveVectorOptimized();
		fp_Send
			(
				fg_Move(ToSend)
				, [_fResponse, pErrorHandled](NStr::CStr const &_Error)
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Response;
						Response.f_SetException(DMibImpExceptionInstance(CExceptionProcessProxyProtocol, NStr::CStr::CFormat("Error sending message to proxy launch server: {}") << _Error));
						_fResponse(Response);
					}
				}
			)
		;
	}

	template <typename tf_CMessage>
	void CProxiedLaunchServer::CInternal::f_SendMessageAsync
		(
			tf_CMessage const &_Message
			, NFunction::TCFunction<void (NConcurrency::TCAsyncResult<typename tf_CMessage::CResponse> const &_Result)> const &_fResponse
		)
	{
		NStorage::TCSharedPointer<NAtomic::TCAtomic<smint>> pErrorHandled = fg_Construct();
		using CResponse = typename tf_CMessage::CResponse;
		auto ErrorScope = fg_OnScopeExit
			(
				[_fResponse, pErrorHandled]
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Response;
						Response.f_SetException(DMibImpExceptionInstance(CExceptionProcessProxyProtocol, "Failed to send message to proxy launch server"));
						_fResponse(Response);
					}
				}
			)
		;
		auto ErrorLambda = fg_LambdaMove(ErrorScope);

		uint32 MessageID = ++m_MessageID;
		if (MessageID == 0)
			MessageID = ++m_MessageID; // Message ID 0 is a notification, which the client doesn't reply to
		NStream::TCBinaryStreamMemory<> Stream;
		Stream << uint8(0); // Not reply
		Stream << MessageID;
		uint32 TypeID = NPrivate::TCTypeToID<tf_CMessage>::mc_Value;
		Stream << TypeID;
		Stream << _Message;

		{
			DMibLock(m_MessageHandlerLock);
			m_MessageHandlers[MessageID] = [_fResponse, ErrorLambda, pErrorHandled](NStream::TCBinaryStreamMemoryPtr<> &_Stream)
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Result;
						try
						{
							CResponse Response;
							_Stream >> Response;
							Result.f_SetResult(fg_Move(Response));
						}
						catch (...)
						{
							Result.f_SetCurrentException();
						}
						(*ErrorLambda).f_Clear();
						_fResponse(Result);
					}
				}
			;
		}

		NContainer::CByteVector ToSend = Stream.f_MoveVectorOptimized();
		fp_Send
			(
				fg_Move(ToSend)
				, [_fResponse, pErrorHandled](NStr::CStr const &_Error)
				{
					if (!pErrorHandled->f_Exchange(1))
					{
						NConcurrency::TCAsyncResult<CResponse> Response;
						Response.f_SetException(DMibImpExceptionInstance(CExceptionProcessProxyProtocol, NStr::CStr::CFormat("Error sending message to proxy launch server: {}") << _Error));
						_fResponse(Response);
					}
				}
			)
		;
	}

	// A notification takes no reply, so the server keeps nothing for it. Output is sent as notifications, as the server can't handle replies while its
	// dispatch thread waits in a stdin write, which can last while the process writes output.
	template <typename tf_CMessage>
	void CProxiedLaunchServer::CInternal::f_SendNotification(tf_CMessage const &_Message)
	{
		NStream::TCBinaryStreamMemory<> Stream;
		Stream << uint8(0); // Not reply
		Stream << uint32(0);
		uint32 TypeID = NPrivate::TCTypeToID<tf_CMessage>::mc_Value;
		Stream << TypeID;
		Stream << _Message;

		f_SendPacket(Stream.f_MoveVectorOptimized());
	}

	CProxiedLaunchClient::CInternal::CLaunchState::CLaunchState(CProxiedLaunchClient::CInternal *_pClient, CProcessLaunchParams const &_Params, EProcessLaunchCloseFlag _DestructFlags)
		: m_pClient(_pClient)
		, m_Params(_Params)
		, m_DestructFlags(_DestructFlags)
		, m_LaunchID(_pClient->f_NewLaunchID())
		, m_bOpen(false)
		, m_bIsRunning(false)
	{
	}

	fp64 CProxiedLaunchClient::CInternal::CLaunchState::f_GetRunningTime() const
	{
		DMibLock(m_RunningTimeLock);
		return m_RunningTime.f_GetTime();
	}

	void CProxiedLaunchClient::CInternal::CLaunchState::f_ReportLaunchFailed(NStorage::TCSharedPointer<CLaunchState> const &_pState, NStr::CStr const &_ErrorStr) const
	{
		f_ReportStateChange(_pState, _ErrorStr, f_GetRunningTime());
	}

	void CProxiedLaunchClient::CInternal::CLaunchState::f_ReportStateChange
		(
			NStorage::TCSharedPointer<CLaunchState> const &_pState
			, CProcessLaunchStateChangeVariant const &_State
			, fp64 _Time
		)
		const
	{
		if (m_Params.m_fOnStateChange)
		{
			if (m_Params.m_fDispatcher)
			{
				auto State = _State;
				m_Params.m_fDispatcher
					(
						[_pState, State, _Time]
						{
							_pState->m_Params.m_fOnStateChange(State, _Time);
						}
					)
				;
			}
			else
				m_Params.m_fOnStateChange(_State, _Time);
		}
	}

	void CProxiedLaunchClient::CInternal::CLaunchState::f_ReportOutput
		(
			NStorage::TCSharedPointer<CLaunchState> const &_pState
			, EProcessLaunchOutputType _OutputType
			, NMib::NStr::CStr const &_Output
		)
		const
	{
		// The client reads from the proxy only once the call that passes the output on has returned, which bounds the output that waits for callbacks
		// that run without a dispatcher. The output handed to m_fDispatcher isn't bounded: the output of every launch of the client comes through the
		// one pipe from the proxy, so pausing that pipe for one consumer would make the other launches wait for it.

		// The server sends stdout and stderr as read, in a string that can hold any byte
		if (m_Params.m_fOnOutputBinary && (_OutputType == EProcessLaunchOutputType_StdOut || _OutputType == EProcessLaunchOutputType_StdErr))
		{
			NContainer::CIOByteVector Output;
			Output.f_Insert((uint8 const *)_Output.f_GetStr(), _Output.f_GetLen());

			if (m_Params.m_fDispatcher)
			{
				m_Params.m_fDispatcher
					(
						[_pState, _OutputType, Output = fg_Move(Output)]
						{
							_pState->m_Params.m_fOnOutputBinary(_OutputType, Output);
						}
					)
				;
			}
			else
				m_Params.m_fOnOutputBinary(_OutputType, Output);

			return;
		}

		if (m_Params.m_fOnOutput)
		{
			if (m_Params.m_fDispatcher)
			{
				m_Params.m_fDispatcher
					(
						[_pState, _OutputType, _Output]
						{
							_pState->m_Params.m_fOnOutput(_OutputType, _Output);
						}
					)
				;
			}
			else
				m_Params.m_fOnOutput(_OutputType, _Output);
		}
	}

	CProxiedLaunchServer::CInternal::CLaunchState::CLaunchState(CProxiedLaunchServer::CInternal *_pServer, uint64 _LaunchID, EProcessLaunchCloseFlag _DestructFlags)
		: m_LaunchID(_LaunchID)
		, m_DestructFlags(_DestructFlags)
		, mp_pServer(_pServer)
	{
	}

	void CProxiedLaunchServer::CInternal::CLaunchState::f_ReportLaunchFailed(NStr::CStr const &_Error) const
	{
		NPrivate::CProcessLaunch_StateChange Message(m_LaunchID, _Error, 0.0);

		auto Server = f_GetServer();

		if (Server.f_GetServer())
		{
			Server.f_GetServer()->f_SendMessageAsync
				(
					Message
					, [](NConcurrency::TCAsyncResult<NPrivate::CProcessLaunch_StateChange::CResponse> const &_Result)
					{
					}
				)
			;
		}
	}

	void CProxiedLaunchServer::CInternal::CLaunchState::f_SendStdOutput(EProcessLaunchOutputType _OutputType, NMib::NStr::CStr const &_Output)
	{
		// The output can start with NUL, which f_IsEmpty treats as the end of the string
		if (_Output.f_GetLen() != 0)
		{
			NPrivate::CProcessLaunch_Output Message(m_LaunchID, _OutputType, _Output);

			// The write can wait for the client while the read lock holds off the detach of the launch. The client reads the output of the proxy until
			// the proxy has exited, and terminates the proxy when it hasn't exited 5 seconds after the disconnect.
			auto Server = f_GetServer();

			if (Server.f_GetServer())
				Server.f_GetServer()->f_SendNotification(Message);
		}
	}
}
