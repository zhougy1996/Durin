#pragma once

// Template implementation for RDG.h; include RDG/RDG.h when authoring graphs.
namespace Durin
{
	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
	auto FRDGBuilder::AddRasterPass(FRDGEventName Name, const ParameterStruct* Parameters,
		ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options) -> FRDGPassHandle
	{
		const auto Pass = AddPass(Name, ERDGPassType::Graphics, Parameters, std::forward<ExecuteFunction>(ExecuteCallback));
		SetRasterPass(Pass, Options);
		return Pass;
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
			|| RDGPrivate::CPassRecorder<ExecuteFunction>)
	auto FRDGBuilder::AddPass(FRDGEventName Name, ERDGPassType Type,
		const ParameterStruct* Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle
	{
		// Preserve the existing recording mode for callbacks accepting both forms.
		constexpr bool bWithParameters = RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>;
		constexpr bool bOwnedList = bWithParameters
			? std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&>
			: std::invocable<ExecuteFunction&, FRHICommandList&>;
		constexpr auto Mode = bOwnedList ? FRDGPass::EMode::Owned : FRDGPass::EMode::Immediate;
		return AddPassInternal<Mode>(Name, Type, Parameters, std::forward<ExecuteFunction>(ExecuteCallback));
	}

	template<FRDGPass::EMode Mode, typename ParameterStruct, typename ExecuteFunction>
	auto FRDGBuilder::AddPassInternal(FRDGEventName Name, ERDGPassType Type,
		const ParameterStruct* Parameters, ExecuteFunction&& Callback) -> FRDGPassHandle
	{
		using FPass = TRDGLambdaPass<ParameterStruct, std::decay_t<ExecuteFunction>, Mode>;
		FRDGPass::FInitializer Init = PreparePass(Name, Type, Parameters, *GetRDGParameterLayout<ParameterStruct>(),
			sizeof(FPass), alignof(FPass));
		auto* Pass = std::construct_at(reinterpret_cast<FPass*>(Init.Storage), Init, std::forward<ExecuteFunction>(Callback));
		return AddParameterizedPass(Pass);
	}
} // namespace Durin
