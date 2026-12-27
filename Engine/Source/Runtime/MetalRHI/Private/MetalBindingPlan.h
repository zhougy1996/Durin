#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "MetalShaderFormat.h"
#include "RHIShaderParameters.h"

namespace Durin
{
	// SDK-free preparation shared by native pipelines and host contract fixtures.
	struct FMetalParameterSlot
	{
		uint32 SetIndex;
		uint32 BindingIndex;
		uint32 ArrayElement;
		ERHIBindingType Type;
		EShaderStageFlags Stages;
		auto Address() const { return std::tuple(SetIndex, BindingIndex, ArrayElement); }
	};
	struct FMetalBindingOperation
	{
		uint32 ParameterIndex;
		uint32 NativeSlot;
		EShaderStageFlags Stage;
	};
	struct FMetalStageBindings
	{
		EShaderStageFlags Stage;
		std::span<const FMetalShaderBinding> Bindings;
	};
	struct FMetalBindingPlan
	{
		std::vector<FMetalParameterSlot> Parameters;
		std::vector<FMetalBindingOperation> Operations;

		auto Find(const FRHIShaderParameterResource& Parameter, EShaderStageFlags Stage) const
			-> std::optional<uint32>
		{
			if (Stage != EShaderStageFlags::Vertex && Stage != EShaderStageFlags::Fragment
				&& Stage != EShaderStageFlags::Compute) return {};
			const auto Key = std::tuple(Parameter.SetIndex, Parameter.BindingIndex, Parameter.ArrayElement);
			const auto It = std::ranges::lower_bound(Parameters, Key, {}, &FMetalParameterSlot::Address);
			if (It == Parameters.end() || It->Address() != Key || It->Type != Parameter.Type
				|| !EnumHasAnyFlags(It->Stages, Stage)) return {};
			return uint32(It - Parameters.begin());
		}
	};

	inline auto PrepareMetalBindings(FMetalStageBindings A, FMetalStageBindings B = {}) -> std::shared_ptr<const FMetalBindingPlan>
	{
		// ShaderFormat validates slot ranges before publishing each ordered map.
		// Each stage contributes at most one operation per slot and no more parameters.
		constexpr size_t MaxOperations = 2 * ShaderFormat::MaximumMetalBindings;
		static_assert(sizeof(FMetalBindingPlan) + MaxOperations *
			(sizeof(FMetalParameterSlot) + sizeof(FMetalBindingOperation)) <= 1024 * 1024);
		auto Plan = std::make_shared<FMetalBindingPlan>();
		const auto Address = [](const FMetalShaderBinding& Binding) {
			return std::pair{Binding.SetIndex, Binding.BindingIndex};
		};
		while (!A.Bindings.empty() || !B.Bindings.empty())
		{
			if (A.Bindings.empty() || (!B.Bindings.empty() && Address(B.Bindings.front()) < Address(A.Bindings.front())))
				std::swap(A, B);
			const auto& Binding = A.Bindings.front();
			const bool Shared = !B.Bindings.empty() && Address(B.Bindings.front()) == Address(Binding);
			const auto Stages = Shared ? A.Stage | B.Stage : A.Stage;
			const uint32 First = static_cast<uint32>(Plan->Parameters.size());
			for (uint32 Element = 0; Element < Binding.Count; ++Element)
			{
				Plan->Parameters.push_back({Binding.SetIndex, Binding.BindingIndex, Element, Binding.Type, Stages});
				Plan->Operations.push_back({First + Element, Binding.Slot + Element, A.Stage});
			}
			if (Shared)
			{
				const auto& Other = B.Bindings.front();
				if (Binding.Type != Other.Type || Binding.Count != Other.Count) return {};
				for (uint32 Element = 0; Element < Binding.Count; ++Element)
					Plan->Operations.push_back({First + Element, Other.Slot + Element, B.Stage});
				B.Bindings = B.Bindings.subspan(1);
			}
			A.Bindings = A.Bindings.subspan(1);
		}
		return Plan;
	}

	// Dense state owns each resource independently, so replacing one entry is O(1).
	class FMetalParameterState
	{
	public:
		auto Reset(std::shared_ptr<const FMetalBindingPlan> InPlan = {}) -> void
		{
			Plan = std::move(InPlan); Values.clear(); Owners.clear();
			const size_t Count = Plan ? Plan->Parameters.size() : 0;
			Values.resize(Count); Owners.resize(Count); Missing = Count;
		}
		auto Find(const FRHIShaderParameterResource& Parameter, EShaderStageFlags Stage) const -> std::optional<uint32>
		{
			return Plan && Parameter.Resource ? Plan->Find(Parameter, Stage) : std::nullopt;
		}
		auto Write(uint32 Index, const FRHIShaderParameterResource& Parameter) -> void
		{
			if (!Owners[Index]) --Missing;
			Values[Index] = Parameter; Owners[Index] = Parameter.Resource;
		}
		auto IsComplete() const -> bool { return Plan && Missing == 0; }
		auto Get(uint32 Index) const -> const FRHIShaderParameterResource& { return Values[Index]; }
		auto OperationsForSubmission() const -> std::span<const FMetalBindingOperation>
		{
			return Plan->Operations;
		}
	private:
		std::shared_ptr<const FMetalBindingPlan> Plan;
		std::vector<FRHIShaderParameterResource> Values;
		std::vector<TRefCountPtr<FRHIResource>> Owners;
		size_t Missing = 0;
	};
}
