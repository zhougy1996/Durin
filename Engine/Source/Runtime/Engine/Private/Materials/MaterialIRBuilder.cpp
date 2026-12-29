#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"

#include "Materials/MaterialAttributeDefinitionMap.h"
#include <memory_resource>

namespace Durin::MIR
{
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
			for (const auto* Value : Values.Values) std::destroy_at(Value);
		}
	};

	FModuleBuilder::FModuleBuilder() : Storage(std::make_unique<FModule::FStorage>())
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			Storage->Attributes.push_back({.AttributeID = Definition.AttributeID,
				.Type = Definition.Semantics.Type, .LegalStages = Definition.Semantics.Stages,
				.Literal = Definition.DefaultValue});
	}

	static auto FindAttribute(auto& Roots, EMaterialProperty Property) -> auto&
	{
		const auto Id = FMaterialAttributeDefinitionMap::GetID(Property);
		const auto It = std::ranges::find(Roots, Id, &FModule::FAttributeRoot::AttributeID);
		check(It != Roots.end());
		return *It;
	}

	auto FModuleBuilder::Attribute(EMaterialProperty Property) -> FModule::FAttributeRoot&
	{
		return FindAttribute(Storage->Attributes, Property);
	}

	auto FModuleBuilder::CustomOutputs() -> std::vector<FModule::FAttributeRoot>&
	{
		return Storage->CustomOutputs;
	}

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

	auto FModuleBuilder::Freeze() && -> FModule
	{
		Storage->Domain = Domain;
		return FModule(std::move(Storage));
	}

	FModule::FModule()
	{
		static const auto Empty = FModuleBuilder{}.Freeze();
		Storage = Empty.Storage;
	}

	auto FModule::GetDomain() const -> EMaterialDomain { return Storage->Domain; }
	auto FModule::GetValues() const -> const FValueList& { return Storage->Values; }
	auto FModule::GetAttributeRoots() const -> const std::vector<FAttributeRoot>& { return Storage->Attributes; }
	auto FModule::GetCustomOutputRoots() const -> const std::vector<FAttributeRoot>& { return Storage->CustomOutputs; }

	auto FModule::GetAttribute(EMaterialProperty Property) const -> const FAttributeRoot&
	{
		return FindAttribute(GetAttributeRoots(), Property);
	}
}
#endif
