#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "EngineAPI.h"
#include "Asset/LoadAudit.h"
#include "DObject/PackageFormat.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin { class DStructBase; class DClass; }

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
	auto ResolvePropertyForLoad(DStructBase* Owner, std::string_view StoredName,
		DurinCodeGen::EPropertyGenFlags Kind, std::string_view Signature) -> FPropertyLoadBinding;

	auto TypeKind(ObjectPackage::FPropertyTypeName Type) -> DurinCodeGen::EPropertyGenFlags;
	auto ResolveTag(const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding;

	// Fixups precede object construction and preserve original identities as
	// evidence. A failed candidate is discarded; evidence is replaced on success.
	auto FixupSerializedNames(ObjectPackage::FLinkerTables& Linker,
		uint64& OutCount, std::vector<FAssetCanonicalizationEvidence>* OutEvidence = nullptr) -> std::expected<void, Durin::UnifiedError::FError>;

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
