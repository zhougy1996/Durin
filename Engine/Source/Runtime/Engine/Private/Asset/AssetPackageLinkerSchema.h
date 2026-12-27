#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "EngineAPI.h"
#include "Asset/LoadAudit.h"
#include "DObject/PackageFormat.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin { class DStructBase; class DClass; struct FArchiveLogicalTypeDescriptor; }

namespace Durin::AssetPrivate::LinkerSchema
{
	enum class EPropertyLoadRoute : uint8 { Current, Deprecated, Removed, Incompatible };
	struct FPropertyLoadBinding
	{
		EPropertyLoadRoute Route = EPropertyLoadRoute::Incompatible;
		FProperty* Property = nullptr;
		// Cooked native fields may lack reflection. A mismatched current property
		// must still reject; this is distinct from a missing native projection.
		bool bHasCurrentProperty = false;
	};

	// One compatibility rule shared by linker admission and the load Archive.
	auto ResolvePropertyForLoad(DStructBase* Owner, const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding;
	auto MatchesNativeType(const FArchiveLogicalTypeDescriptor& Input, ObjectPackage::FPropertyTypeName Type) -> bool;
	auto TypeKind(ObjectPackage::FPropertyTypeName Type) -> DurinCodeGen::EPropertyGenFlags;

	// One package application owns the bindings. Native descriptors remain specific to each Serialize call.
	using FBoundTypes = std::unordered_map<FName, DStructBase*>;
	class FLoadSchema
	{
	public:
		// Fixups precede object construction and preserve original identities as
		// evidence. A failed candidate is discarded; evidence is replaced on success.
		auto FixupSerializedNames(ObjectPackage::FLinkerTables& Linker,
			uint64& OutCount, std::vector<FAssetCanonicalizationEvidence>* OutEvidence = nullptr) -> std::expected<void, Durin::UnifiedError::FError>;
		auto FindOwner(FName Name) -> DStructBase*;
		auto Resolve(const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding;
	private:
		// Standalone archive reads have no linker. Linked reads use only owner-bound identities.
		std::optional<FBoundTypes> Types;
		// Adjacent native fields and repeated struct elements usually share an owner.
		FName LastOwnerName;
		DStructBase* LastOwner = nullptr;

		using FKey = std::tuple<std::string, std::string, ObjectPackage::FPropertyTypeName>;
		std::map<FKey, FPropertyLoadBinding, std::less<>> Bindings;
	};

	// DAST orders both names by unsigned bytes. Redirects can change either name.
	inline auto TagKey(const ObjectPackage::FPropertyTag& Tag) -> std::pair<std::string_view, std::string_view>
	{
		return {Tag.DeclaringType, Tag.FieldName};
	}

	auto TypeSignature(ObjectPackage::FPropertyTypeName Type) -> std::string;

	// Re-intern only changed paths. Views into the original type remain valid.
	template<typename F>
	auto RemapType(ObjectPackage::FPropertyTypeName Type, const F& Rename) -> ObjectPackage::FPropertyTypeName
	{
		if (Type.IsEmpty()) return {};
		const auto Parameters = Type.GetParameters();
		std::vector<ObjectPackage::FPropertyTypeName> Changed;
		for (size_t Index = 0; Index < Parameters.size(); ++Index)
		{
			const auto Child = RemapType(Parameters[Index], Rename);
			if (Child.IsEmpty()) return {};
			if (Child == Parameters[Index]) continue;
			if (Changed.empty()) Changed.assign(Parameters.begin(), Parameters.end());
			Changed[Index] = Child;
		}
		std::string Name = Type.GetQualifiedName();
		if (!Name.empty()) Rename(Type.GetKind(), Name);
		if (Changed.empty() && Name == Type.GetQualifiedName()) return Type;
		return ObjectPackage::FPropertyTypeName::TryIntern(Type.GetKind(), Name,
			Type.GetNumericParameter(), Changed.empty() ? Parameters : std::span<const ObjectPackage::FPropertyTypeName>(Changed));
	}

	auto TypeWidth(ObjectPackage::EValueKind Kind) -> uint64;
	auto IntrinsicName(uint64 Layout) -> std::string_view;
}
