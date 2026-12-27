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

	// Track reserved arena pages, including unused tails and alignment padding.
	class FArenaPages final : public std::pmr::memory_resource
	{
	public:
		size_t Bytes = 0;
		size_t Blocks = 0;

	private:
		auto do_allocate(size_t Size, size_t Alignment) -> void* override
		{
			auto* Page = std::pmr::new_delete_resource()->allocate(Size, Alignment);
			Bytes += Size;
			++Blocks;
			return Page;
		}
		auto do_deallocate(void* Page, size_t Size, size_t Alignment) -> void override
		{
			std::pmr::new_delete_resource()->deallocate(Page, Size, Alignment);
		}
		auto do_is_equal(const std::pmr::memory_resource& Other) const noexcept -> bool override
		{
			return this == &Other;
		}
	};

	struct FModule::FStorage
	{
		FArenaPages Pages;
		std::pmr::monotonic_buffer_resource Arena{512, &Pages};
		FValueList Values;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		std::vector<FAttributeRoot> Attributes;
		std::vector<FAttributeRoot> CustomOutputs;
		size_t DynamicBytes = 0;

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
		if (const auto* Parameter = Stored->As<FParameter>()) Storage->DynamicBytes += Parameter->GetName().capacity();
		if (const auto* Call = Stored->As<FShaderFunctionCall>()) Storage->DynamicBytes += Call->GetDynamicBytes();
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

	auto FModule::GetArenaBlockCount() const -> size_t { return Storage->Pages.Blocks; }

	auto FModule::GetRetainedBytes() const -> size_t
	{
		return sizeof(FStorage) + Storage->Pages.Bytes + Storage->DynamicBytes
			+ Storage->Values.Values.capacity() * sizeof(const FValue*)
			+ (Storage->Attributes.capacity() + Storage->CustomOutputs.capacity()) * sizeof(FAttributeRoot);
	}
}
#endif
