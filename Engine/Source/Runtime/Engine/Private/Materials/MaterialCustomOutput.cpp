#include "Materials/MaterialCustomOutput.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialCustomOutputRegistration.h"
#include "Misc/AssertionMacros.h"

namespace Durin
{
	namespace
	{
		auto RegisteredOutputs() -> std::vector<FMaterialCustomOutputDefinition>&
		{
			static std::vector<FMaterialCustomOutputDefinition> Definitions;
			return Definitions;
		}
	}

	FMaterialCustomOutputRegistration::FMaterialCustomOutputRegistration(const FMaterialCustomOutputDefinition& Definition)
	{
		auto& Definitions = RegisteredOutputs();
		requiref(!std::ranges::contains(Definitions, Definition.FunctionName, &FMaterialCustomOutputDefinition::FunctionName),
			"Custom output function names must be unique.");
		for (const auto& Slot : Definition.Outputs)
			requiref(!FindMaterialCustomOutputSlot(Slot.Id) && std::ranges::count(Definition.Outputs, Slot.Id, &FMaterialCustomOutputSlot::Id) == 1,
				"Custom output slot IDs must be unique.");
		Definitions.push_back(Definition);
		std::ranges::sort(Definitions, {}, &FMaterialCustomOutputDefinition::FunctionName);
	}
	auto GetMaterialCustomOutputs() -> std::span<const FMaterialCustomOutputDefinition>
	{
		return RegisteredOutputs();
	}
	auto FindMaterialCustomOutputSlot(FGuid Id) -> const FMaterialCustomOutputSlot*
	{
		for (const auto& Family : GetMaterialCustomOutputs())
			for (const auto& Slot : Family.Outputs)
				if (Slot.Id == Id) return &Slot;
		return nullptr;
	}

	auto MIR::FModule::GetCustomOutput(FGuid Id) -> FAttributeRoot&
	{
		auto It = std::ranges::find(CustomOutputRoots, Id, &FAttributeRoot::AttributeID);
		if (It != CustomOutputRoots.end()) return *It;
		const auto* Slot = FindMaterialCustomOutputSlot(Id);
		check(Slot);
		return CustomOutputRoots.emplace_back(FAttributeRoot{.AttributeID = Id, .Type = Slot->Semantics.Type,
			.LegalStages = Slot->Semantics.Stages, .SpatialKind = Slot->Semantics.Kind,
			.CoordinateSpace = Slot->Semantics.Space, .Literal = Slot->DefaultValue});
	}
	auto MIR::FModule::GetCustomOutput(FGuid Id) const -> const FAttributeRoot&
	{
		const auto It = std::ranges::find(CustomOutputRoots, Id, &FAttributeRoot::AttributeID);
		check(It != CustomOutputRoots.end());
		return *It;
	}
}
