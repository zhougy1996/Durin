#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"

#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialCustomOutput.h"
#include <memory_resource>

namespace Durin::MIR
{
	FModuleRoots::FModuleRoots()
	{
		const auto AddRoot = [&](const FMaterialAttributeDefinition& Definition) {
			AttributeRoots.push_back({.AttributeID = Definition.AttributeID,
				.Type = Definition.Semantics.Type, .LegalStages = Definition.Semantics.Stages,
				.Literal = Definition.DefaultValue});
		};
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions()) AddRoot(Definition);
	}
	auto FModuleRoots::Attribute(EMaterialProperty Property) -> FAttributeRoot&
	{
		auto ID = FMaterialAttributeDefinitionMap::GetID(Property);
		for (auto& Root : AttributeRoots) if (Root.AttributeID == ID) return Root;
		check(false);
		return AttributeRoots.front();
	}

	auto FModuleRoots::CustomOutput(FGuid Id) -> FAttributeRoot&
	{
		auto It = std::ranges::find(CustomOutputRoots, Id, &FAttributeRoot::AttributeID);
		if (It != CustomOutputRoots.end()) return *It;
		const auto* Slot = FindMaterialCustomOutputSlot(Id);
		check(Slot);
		return CustomOutputRoots.emplace_back(FAttributeRoot{.AttributeID = Id, .Type = Slot->Semantics.Type,
			.LegalStages = Slot->Semantics.Stages, .Literal = Slot->DefaultValue});
	}

	struct FModule::FStorage
	{
		std::pmr::monotonic_buffer_resource Arena{512, std::pmr::new_delete_resource()};
		FValueList Values;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		std::vector<FAttributeRoot> Attributes;
		std::vector<FAttributeRoot> CustomOutputs;

		~FStorage()
		{
			// The index doubles as the destruction list on both abort and last release.
			for (const auto& Value : Values.View()) std::destroy_at(&Value);
		}
	};

	FModuleBuilder::FModuleBuilder() : Storage(std::make_unique<FModule::FStorage>()) {}
	FModuleBuilder::~FModuleBuilder() = default;

	auto FModuleBuilder::GetValues() const -> const FValueList&
	{
		check(Storage);
		return Storage->Values;
	}

	auto FModuleBuilder::Append(FValue&& Value) -> const FValue&
	{
		check(Storage);
		auto& Entries = Storage->Values.Values;
		const auto Index = static_cast<uint32>(Entries.size());
		// Grow the index before construction. No fallible work may separate
		// construction from registration for destruction.
		if (Entries.size() == Entries.capacity()) Entries.reserve(std::max<size_t>(8, Entries.size() * 2));
		auto* Stored = Value.Visit([&]<class T>(T& Node) -> FValue* {
			auto* Address = static_cast<T*>(Storage->Arena.allocate(sizeof(T), alignof(T)));
			return std::construct_at(Address, std::move(Node));
		});
		Stored->Ordinal = Index;
		Entries.push_back(Stored);
		return *Stored;
	}

	auto FModuleBuilder::Freeze(const FModuleRoots& Roots) && -> FModule
	{
		check(Storage);
		Storage->Domain = Roots.Domain;
		Storage->Attributes = Roots.AttributeRoots;
		Storage->CustomOutputs = Roots.CustomOutputRoots;
		return FModule(std::move(Storage));
	}

	FModule::FModule()
	{
		static const auto Empty = FModuleBuilder{}.Freeze({});
		Storage = Empty.Storage;
	}

	auto FModule::GetDomain() const -> EMaterialDomain { return Storage->Domain; }
	auto FModule::GetValues() const -> const FValueList& { return Storage->Values; }
	auto FModule::GetAttributeRoots() const -> const std::vector<FAttributeRoot>& { return Storage->Attributes; }
	auto FModule::GetCustomOutputRoots() const -> const std::vector<FAttributeRoot>& { return Storage->CustomOutputs; }

	auto FModule::GetAttribute(EMaterialProperty Property) const -> const FAttributeRoot&
	{
		const auto& Roots = GetAttributeRoots();
		const auto It = std::ranges::find(Roots, FMaterialAttributeDefinitionMap::GetID(Property), &FAttributeRoot::AttributeID);
		check(It != Roots.end());
		return *It;
	}

	auto FModule::GetCustomOutput(FGuid Id) const -> const FAttributeRoot&
	{
		const auto& Roots = GetCustomOutputRoots();
		const auto It = std::ranges::find(Roots, Id, &FAttributeRoot::AttributeID);
		check(It != Roots.end());
		return *It;
	}
}
#endif
