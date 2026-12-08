#pragma once

// Template implementation for RDG.h; include RDG/RDG.h when authoring graphs.
namespace Durin
{
	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (std::invocable<ExecuteFunction&, FRHICommandListImmediate&, const ParameterStruct&>
			|| std::invocable<ExecuteFunction&, FRHICommandListImmediate&>)
	auto FRDGBuilder::AddRasterPass(std::string_view Name, const TRDGParametersRef<ParameterStruct>& Parameters,
		ExecuteFunction&& ExecuteCallback, const FRDGRasterPassOptions& Options) -> FRDGPassHandle
	{
		const auto Pass = AddPass(Name, ERDGPassType::Graphics, Parameters, std::forward<ExecuteFunction>(ExecuteCallback));
		SetRasterPass(Pass, Options);
		return Pass;
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	auto FRDGBuilder::AddParallelRasterPass(std::string_view Name, const TRDGParametersRef<ParameterStruct>& Parameters,
		ExecuteFunction&& Execute, FRDGRasterPassOptions Options) -> FRDGPassHandle
	{
		RequireBuilding();
		Parameters.bSubmitted = true;
		auto Pass = AddParameterizedPass(Name, ERDGPassType::Graphics, Parameters.Layout, Parameters.Data,
			Parameters.AllocationIndex, Parameters.Lifetime.lock(), {}, {},
			[Data = Parameters.Data, Callback = std::forward<ExecuteFunction>(Execute)](auto& Commands, auto PassInfo) mutable {
				Callback(Commands, *Data, std::move(PassInfo));
			});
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
			alignof(ParameterStruct), Layout,
			[](void* Value) { std::destroy_at(
				static_cast<ParameterStruct*>(Value)); }, Lifetime, AllocationIndex);
		FStorageConstructionScope Construction(*this);
		auto* Parameters = std::construct_at(
			static_cast<ParameterStruct*>(Storage));
		MarkParameterStorageConstructed(AllocationIndex);
		return {Parameters, std::move(Lifetime), Layout, AllocationIndex};
	}

	template<typename ParameterStruct, typename ExecuteFunction>
	requires CRDGParameters<ParameterStruct>
		&& (RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>
			|| RDGPrivate::CPassRecorder<ExecuteFunction>)
	auto FRDGBuilder::AddPass(std::string_view Name, ERDGPassType Type,
		const TRDGParametersRef<ParameterStruct>& Parameters, ExecuteFunction&& ExecuteCallback) -> FRDGPassHandle
	{
		RequireBuilding();
		// Preserve the existing recording mode for callbacks accepting both forms.
		constexpr bool bWithParameters = RDGPrivate::CPassRecorder<ExecuteFunction, const ParameterStruct&>;
		constexpr bool bOwnedList = bWithParameters
			? std::invocable<ExecuteFunction&, FRHICommandList&, const ParameterStruct&>
			: std::invocable<ExecuteFunction&, FRHICommandList&>;
		using CommandListType = std::conditional_t<bOwnedList, FRHICommandList, FRHICommandListImmediate>;
		auto Record = [Data = Parameters.Data, Callback = std::forward<ExecuteFunction>(ExecuteCallback)](
			CommandListType& Commands) mutable {
			if constexpr (bWithParameters)
				std::invoke(Callback, Commands, *Data);
			else
				std::invoke(Callback, Commands);
		};
		Parameters.bSubmitted = true;
		if constexpr (bOwnedList)
			return AddParameterizedPass(Name, Type, Parameters.Layout, Parameters.Data, Parameters.AllocationIndex,
				Parameters.Lifetime.lock(), {}, std::move(Record));
		else
			return AddParameterizedPass(Name, Type, Parameters.Layout, Parameters.Data, Parameters.AllocationIndex,
				Parameters.Lifetime.lock(), std::move(Record));
	}

	template<typename ParameterStruct>
	requires CRDGParameters<ParameterStruct>
	auto FRDGBuilder::AddTestPass(std::string_view Name, ERDGPassType Type,
		const TRDGParametersRef<ParameterStruct>& Parameters,
		FRDGPassExecute Execute) -> FRDGPassHandle
	{
		RequireBuilding();
		Parameters.bSubmitted = true;
		return AddParameterizedPass(Name, Type, Parameters.Layout, Parameters.Data, Parameters.AllocationIndex,
			Parameters.Lifetime.lock(), std::move(Execute));
	}
} // namespace Durin
