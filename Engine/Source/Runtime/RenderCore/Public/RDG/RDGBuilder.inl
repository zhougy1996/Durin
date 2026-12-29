#pragma once

// Template implementation for RDG.h; include RDG/RDG.h when authoring graphs.
namespace Durin
{
	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
	auto FRDGBuilder::AddRasterPass(const FRDGEventName& Name, const ParameterStruct* Parameters,
		ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options) -> FRDGPassHandle
	{
		return AddPassInternal(Name, ERDGPassType::Graphics, Parameters, std::forward<ExecuteFunction>(ExecuteCallback), &Options);
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
			|| RDGPrivate::CPassRecorder<ExecuteFunction>)
	auto FRDGBuilder::AddPass(const FRDGEventName& Name, ERDGPassType Type,
		const ParameterStruct* Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle
	{
		return AddPassInternal(Name, Type, Parameters, std::forward<ExecuteFunction>(ExecuteCallback));
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	auto FRDGBuilder::AddPassInternal(const FRDGEventName& Name, ERDGPassType Type,
		const ParameterStruct* Parameters, ExecuteFunction&& Callback, const FRDGRasterPassOptions* Raster,
		const FRDGBufferTransfer* Transfer) -> FRDGPassHandle
	{
		// Preserve the existing recording mode for callbacks accepting both forms.
		constexpr bool bWithParameters = RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>;
		constexpr bool bOwnedList = bWithParameters
			? std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&>
			: std::invocable<ExecuteFunction&, FRHICommandList&>;
		using FCallback = std::decay_t<ExecuteFunction>;
		using FList = std::conditional_t<bOwnedList, FRHICommandList, FRHICommandListImmediate>;
		auto Invoke = [](void* Storage, FRHICommandList& Commands, const void* Values) {
			auto& Record = *static_cast<FCallback*>(Storage);
			auto& List = static_cast<FList&>(Commands);
			if constexpr (bWithParameters)
				std::invoke(Record, List, *static_cast<const ParameterStruct*>(Values));
			else
				std::invoke(Record, List);
		};
		auto* Record = AllocObject<FCallback>(std::forward<ExecuteFunction>(Callback));
		return AddParameterizedPass(Name, Type, Parameters, *GetRDGParameterLayout<ParameterStruct>(),
			{Record, Invoke, bOwnedList}, Raster, Transfer);
	}
} // namespace Durin
