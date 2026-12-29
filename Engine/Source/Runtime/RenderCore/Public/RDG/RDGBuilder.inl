#pragma once

// Template implementation for RDG.h; include RDG/RDG.h when authoring graphs.
namespace Durin
{
	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
			|| RDGPrivate::CPassRecorder<ExecuteFunction>)
	auto FRDGBuilder::AddPass(FRHIEventNameView Name, const ParameterStruct* Parameters, ERDGPassFlags Flags,
		ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle
	{
		return AddPassInternal(Name, Parameters, Flags, std::forward<ExecuteFunction>(ExecuteCallback));
	}

	template<bool WithTransfer, typename ParameterStruct, typename ExecuteFunction>
	auto FRDGBuilder::AddPassInternal(FRHIEventNameView Name, const ParameterStruct* Parameters, ERDGPassFlags Flags,
		ExecuteFunction&& Callback, const FRDGBufferTransfer* Transfer) -> FRDGPassHandle
	{
		// Preserve the existing recording mode for callbacks accepting both forms.
		constexpr bool bWithParameters = RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>;
		constexpr bool bOwnedList = WithTransfer || (bWithParameters
			? std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&>
			: std::invocable<ExecuteFunction&, FRHICommandList&>);
		using FCallback = std::decay_t<ExecuteFunction>;
		using FList = std::conditional_t<bOwnedList, FRHICommandList, FRHICommandListImmediate>;
		auto Invoke = [](void* Storage, FRHICommandList& Commands, const void* Values, const FRDGBufferTransfer* Data) {
			auto& Record = *static_cast<FCallback*>(Storage);
			auto& List = static_cast<FList&>(Commands);
			if constexpr (WithTransfer)
				std::invoke(Record, List, *static_cast<const ParameterStruct*>(Values), *Data);
			else if constexpr (bWithParameters)
				std::invoke(Record, List, *static_cast<const ParameterStruct*>(Values));
			else
				std::invoke(Record, List);
		};
		return AddParameterizedPass(Name, Parameters, Flags, *GetRDGParameterLayout<ParameterStruct>(), Transfer,
			sizeof(FCallback), alignof(FCallback), [&](void* Storage) {
				return RDGPrivate::FPassRecorder{
					::new (Storage) FCallback(std::forward<ExecuteFunction>(Callback)), Invoke,
					[](void* Object) { std::destroy_at(static_cast<FCallback*>(Object)); }, bOwnedList};
			});
	}
} // namespace Durin
