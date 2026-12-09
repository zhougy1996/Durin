#pragma once

// Template implementation for RDG.h; include RDG/RDG.h when authoring graphs.
namespace Durin
{
	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
	auto FRDGBuilder::AddRasterPass(FRDGEventName Name, const TRDGParametersRef<ParameterStruct>& Parameters,
		ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options) -> FRDGPassHandle
	{
		const auto Pass = AddPass(Name, ERDGPassType::Graphics, Parameters, std::forward<ExecuteFunction>(ExecuteCallback));
		SetRasterPass(Pass, Options);
		return Pass;
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	auto FRDGBuilder::AddParallelRasterPass(FRDGEventName Name, const TRDGParametersRef<ParameterStruct>& Parameters,
		ExecuteFunction&& Execute, FRDGRasterPassOptions Options) -> FRDGPassHandle
	{
		auto Pass = AddPassInternal<FRDGPass::EMode::ParallelRaster>(Name, ERDGPassType::Graphics,
			Parameters, std::forward<ExecuteFunction>(Execute));
		Options.bAllowMerge = false;
		SetRasterPass(Pass, Options);
		return Pass;
	}

	template<typename ParameterStruct>
	requires CRDGParameters<ParameterStruct>
	auto FRDGBuilder::AllocParameters() -> TRDGParametersRef<ParameterStruct>
	{
		RequireBuilding();
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		static_assert(std::default_initializable<ParameterStruct>,
			"Render graph parameter structs must be default constructible");
		static_assert(std::destructible<ParameterStruct>,
			"Render graph parameter structs must be destructible");
		std::weak_ptr<void> Lifetime;
		size_t AllocationIndex = TRDGParametersRef<ParameterStruct>::InvalidAllocationIndex;
		const auto* Layout = GetRDGParameterLayout<ParameterStruct>();
		void* Storage = AllocateParameterStorage(sizeof(ParameterStruct),
			alignof(ParameterStruct), *Layout,
			[](const void* Value) { std::destroy_at(
				static_cast<const ParameterStruct*>(Value)); }, Lifetime, AllocationIndex);
		FStorageConstructionScope Construction(*this);
		auto* Parameters = std::construct_at(
			static_cast<ParameterStruct*>(Storage));
		MarkParameterStorageConstructed(AllocationIndex);
		return {Parameters, std::move(Lifetime), AllocationIndex};
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
			|| RDGPrivate::CPassRecorder<ExecuteFunction>)
	auto FRDGBuilder::AddPass(FRDGEventName Name, ERDGPassType Type,
		const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle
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
		const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& Callback) -> FRDGPassHandle
	{
		using FPass = TRDGLambdaPass<ParameterStruct, std::decay_t<ExecuteFunction>, Mode>;
		FRDGPass::FInitializer Init = PreparePass(Name, Type, Parameters.Data, Parameters.AllocationIndex,
			Parameters.Lifetime.lock(), sizeof(FPass), alignof(FPass));
		Parameters.bSubmitted = true;
		auto* Pass = std::construct_at(reinterpret_cast<FPass*>(Init.Storage), Init, std::forward<ExecuteFunction>(Callback));
		return AddParameterizedPass(Pass);
	}
} // namespace Durin
