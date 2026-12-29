#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "EngineAPI.h"
#include "Asset/LoadAudit.h"
#include "DObject/PackageFormat.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin { class DStructBase; class DClass; class DEnum; class DStruct; struct FArchiveLogicalTypeDescriptor; }

namespace Durin::AssetPrivate::LinkerSchema
{
	enum class EPropertyLoadRoute : uint8 { Current, Native, Deprecated, Removed, Incompatible };
	struct FPropertyLoadBinding
	{
		EPropertyLoadRoute Route = EPropertyLoadRoute::Incompatible;
		FProperty* Property = nullptr;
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
		auto BindTypes() -> FBoundTypes& { return Types ? *Types : Types.emplace(); }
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

	// Temporary lookup caches for one owner-thread slice. Bound types survive yields.
	class FIdentityNormalizer
	{
	public:
		FIdentityNormalizer(FLoadSchema& Schema, const FPackagePath& Package, uint64& Count, FAssetLoadAudit* Audit)
			: Bound(Schema.BindTypes()), Package(Package), Count(Count), Audit(Audit) {}
		auto ExportClass(std::string& Name, size_t Index) -> DClass*;
		auto NormalizeTag(ObjectPackage::FPropertyTag& Tag, const std::string& Path) -> DClass*;
		auto Finish(ObjectPackage::FLinkerTables& Linker) -> void;
	private:
		auto Class(std::string& Name) -> DClass*;
		auto Struct(std::string& Name) -> DStruct*;
		auto Enum(std::string& Name) -> void;
		auto Field(DStructBase* Owner, std::string& Name) -> void;
		auto Record(const std::string& Stored, const std::string& Current, EAssetReflectedIdentityKind Kind,
			EAssetSerializedIdentityLocation Where, const std::string& Path) -> void;
		FBoundTypes& Bound;
		std::unordered_map<std::string, DClass*> Classes;
		std::unordered_map<std::string, DStruct*> Structs;
		std::unordered_map<std::string, DEnum*> Enums;
		std::map<DStructBase*, std::unordered_map<std::string, FProperty*>> FieldNames;
		const FPackagePath& Package;
		uint64& Count;
		FAssetLoadAudit* Audit;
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
