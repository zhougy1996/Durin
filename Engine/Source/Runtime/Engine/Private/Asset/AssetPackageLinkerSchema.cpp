#include "AssetPackageLinkerSchema.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/PackageTypeSignature.h"

namespace Durin::AssetPrivate::LinkerSchema
{
	auto TypeKind(ObjectPackage::FPropertyTypeName Type)
		-> DurinCodeGen::EPropertyGenFlags
	{
		using K = DurinCodeGen::EPropertyGenFlags;
		while (Type.GetKind() == ObjectPackage::EValueKind::FixedArray)
			Type = Type.GetParameter(0);
		switch (Type.GetKind())
		{
		case ObjectPackage::EValueKind::Bool: return K::Bool;
		case ObjectPackage::EValueKind::I8: return K::Int8;
		case ObjectPackage::EValueKind::I16: return K::Int16;
		case ObjectPackage::EValueKind::I32: return K::Int32;
		case ObjectPackage::EValueKind::I64: return K::Int64;
		case ObjectPackage::EValueKind::U8: return K::UInt8;
		case ObjectPackage::EValueKind::U16: return K::UInt16;
		case ObjectPackage::EValueKind::U32: return K::UInt32;
		case ObjectPackage::EValueKind::U64: return K::UInt64;
		case ObjectPackage::EValueKind::F32: return K::Float;
		case ObjectPackage::EValueKind::F64: return K::Double;
		case ObjectPackage::EValueKind::String: return K::String;
		case ObjectPackage::EValueKind::Name: return K::Name;
		case ObjectPackage::EValueKind::Guid: return K::Guid;
		case ObjectPackage::EValueKind::Enum: return K::Enum;
		case ObjectPackage::EValueKind::Intrinsic:
		case ObjectPackage::EValueKind::Struct: return K::Struct;
		case ObjectPackage::EValueKind::Array: return K::Array;
		case ObjectPackage::EValueKind::Map: return K::Map;
		case ObjectPackage::EValueKind::HardReference: return K::Object;
		case ObjectPackage::EValueKind::SoftReference: return K::SoftObject;
		case ObjectPackage::EValueKind::Byte:
		case ObjectPackage::EValueKind::Bytes: return K::Blob;
		case ObjectPackage::EValueKind::BulkData: return K::BulkData;
		case ObjectPackage::EValueKind::FixedArray: break;
		}
		return K::None;
	}

	auto TypeWidth(ObjectPackage::EValueKind Kind) -> uint64
	{
		switch (Kind)
		{
		case ObjectPackage::EValueKind::Bool:
		case ObjectPackage::EValueKind::I8:
		case ObjectPackage::EValueKind::U8: return 1;
		case ObjectPackage::EValueKind::I16:
		case ObjectPackage::EValueKind::U16: return 2;
		case ObjectPackage::EValueKind::I32:
		case ObjectPackage::EValueKind::U32:
		case ObjectPackage::EValueKind::F32: return 4;
		case ObjectPackage::EValueKind::I64:
		case ObjectPackage::EValueKind::U64:
		case ObjectPackage::EValueKind::F64: return 8;
		default: return 0;
		}
	}

	auto IntrinsicName(uint64 Layout) -> std::string_view
	{
		switch (Layout)
		{
		case 1: return "Durin::FVector2"; case 2: return "Durin::FVector3";
		case 3: return "Durin::FVector4"; case 4: return "Durin::FQuat";
		case 5: return "Durin::FTransform"; case 6: return "Durin::FLinearColor";
		default: return {};
		}
	}

	auto TypeSignature(ObjectPackage::FPropertyTypeName Type) -> std::string
	{
		while (Type.GetKind() == ObjectPackage::EValueKind::FixedArray)
			Type = Type.GetParameter(0);
		using K = DurinCodeGen::EPropertyGenFlags;
		switch (Type.GetKind())
		{
		case ObjectPackage::EValueKind::Array:
			return std::format("Array<{}>", TypeSignature(Type.GetParameter(0)));
		case ObjectPackage::EValueKind::Map:
			return std::format("Map<{},{}>", TypeSignature(Type.GetParameter(0)), TypeSignature(Type.GetParameter(1)));
		case ObjectPackage::EValueKind::HardReference:
			return std::format("Object:{}:true", Type.GetQualifiedName().empty() ? "DObject" : Type.GetQualifiedName());
		case ObjectPackage::EValueKind::SoftReference:
			return std::format("SoftObject:{}:v1", Type.GetQualifiedName().empty() ? "DObject" : Type.GetQualifiedName());
		case ObjectPackage::EValueKind::Enum:
			return std::format("Enum:{}:{}", Type.GetQualifiedName(),
				TypeWidth(static_cast<ObjectPackage::EValueKind>(Type.GetNumericParameter())));
		case ObjectPackage::EValueKind::Struct: return std::format("Struct<{}>", Type.GetQualifiedName());
		case ObjectPackage::EValueKind::Intrinsic: return std::format("Struct<{}>", IntrinsicName(Type.GetNumericParameter()));
		case ObjectPackage::EValueKind::String: return std::format("{}:v1", uint32(K::String));
		case ObjectPackage::EValueKind::Name: return std::format("{}:v1", uint32(K::Name));
		case ObjectPackage::EValueKind::Guid: return std::format("{}:v1", uint32(K::Guid));
		case ObjectPackage::EValueKind::Byte:
		case ObjectPackage::EValueKind::Bytes: return std::format("{}:v1", uint32(K::Blob));
		case ObjectPackage::EValueKind::BulkData: return std::format("{}:v1", uint32(K::BulkData));
		default: return std::format("{}:{}", uint32(TypeKind(Type)), TypeWidth(Type.GetKind()));
		}
	}
	auto ResolvePropertyForLoad(DStructBase* Owner, std::string_view StoredName,
		DurinCodeGen::EPropertyGenFlags Kind, std::string_view Signature) -> FPropertyLoadBinding
	{
		if (!Owner) return {};
		FProperty* Current = Owner->FindPropertyByName(FName(StoredName), EPropertyScope::DeclaredOnly);
		if (Current && !Current->IsDeprecated() && PackagePrivate::GetSerializedKind(*Current) == Kind
			&& PackagePrivate::GetSerializedTypeSignature(Current) == Signature)
			return {EPropertyLoadRoute::Current, Current, true};
		FProperty* Match = nullptr;
		bool bAmbiguous = false;
		bool bHistoricalIdentity = false;
		Owner->ForEachProperty([&](FProperty* Property) {
			const auto* Route = Property ? Property->GetDeprecation() : nullptr;
			if (!Route || Route->HistoricalName.ToString() != StoredName) return;
			bHistoricalIdentity = true;
			if (PackagePrivate::GetSerializedKind(*Property) != Kind
				|| PackagePrivate::GetSerializedTypeSignature(Property) != Signature) return;
			if (Match) bAmbiguous = true;
			else Match = Property;
		}, EPropertyScope::DeclaredOnly);
		if (Match && !bAmbiguous) return {EPropertyLoadRoute::Deprecated, Match, Current != nullptr};
		if (!Current && !bHistoricalIdentity) return {EPropertyLoadRoute::Removed};
		return {EPropertyLoadRoute::Incompatible, nullptr, Current != nullptr};
	}

	auto ResolveTag(const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding
	{
		DStructBase* Owner = FindClassByQualifiedName(FName(Tag.DeclaringType));
		if (!Owner) Owner = FindStructByQualifiedName(FName(Tag.DeclaringType));
		return ResolvePropertyForLoad(Owner, Tag.FieldName, TypeKind(Tag.Type), TypeSignature(Tag.Type));
	}

	namespace
	{
		// Registry lookups are local to this preprocessing pass. Evidence and the
		// normalized tables use the same resolved identity, rather than two walks.
		class FIdentityNormalizer
		{
		public:
			auto Class(std::string& Name) -> DClass*
			{
				const auto [It, Added] = Classes.try_emplace(Name);
				if (Added) It->second = FindClassBySerializedName(FName(Name));
				if (It->second) Name = It->second->GetQualifiedName().ToString();
				return It->second;
			}
			auto Struct(std::string& Name) -> DStruct*
			{
				const auto [It, Added] = Structs.try_emplace(Name);
				if (Added) It->second = FindStructBySerializedName(FName(Name));
				if (It->second) Name = It->second->GetQualifiedName().ToString();
				return It->second;
			}
			auto Enum(std::string& Name) -> void
			{
				const auto [It, Added] = Enums.try_emplace(Name);
				if (Added) It->second = FindEnumBySerializedName(FName(Name));
				if (It->second) Name = It->second->GetQualifiedName().ToString();
			}
			auto Field(DStructBase* Owner, std::string& Name) -> void
			{
				if (!Owner) return;
				auto& Names = FieldNames[Owner];
				const auto [It, Added] = Names.try_emplace(Name);
				if (Added) It->second = Owner->FindPropertyBySerializedName(FName(Name), EPropertyScope::DeclaredOnly);
				if (It->second) Name = It->second->NamePrivate.ToString();
			}
		private:
			std::unordered_map<std::string, DClass*> Classes;
			std::unordered_map<std::string, DStruct*> Structs;
			std::unordered_map<std::string, DEnum*> Enums;
			std::map<DStructBase*, std::unordered_map<std::string, FProperty*>> FieldNames;
		};
	}

	auto FixupSerializedNames(ObjectPackage::FLinkerTables& Linker,
		uint64& OutCount, std::vector<FAssetCanonicalizationEvidence>* OutEvidence) -> std::expected<void, Durin::UnifiedError::FError>
	{
		const auto& PackagePath = Linker.Metadata.PackagePath;
		FIdentityNormalizer Normalize;
		std::vector<FAssetCanonicalizationEvidence> Evidence;
		uint64 Count = 0;
		using K = ObjectPackage::EValueKind;
		using Identity = EAssetReflectedIdentityKind;
		using Location = EAssetSerializedIdentityLocation;
		auto Record = [&](std::string Stored, const std::string& Current, Identity Kind,
			Location Where, const std::string& Path) {
			if (Stored == Current) return;
			++Count;
			if (OutEvidence) Evidence.push_back({PackagePath, std::move(Stored), Current, Kind, Where, Path});
		};
		auto Visit = [&](auto& Self, auto& Value, const std::string& Path) -> bool {
			std::set<std::pair<std::string_view, std::string_view>> Seen;
			for (size_t Index = 0; Index < Value.Properties.size(); ++Index)
			{
				auto& Tag = Value.Properties[Index];
				const auto FieldPath = OutEvidence ? std::format("{}.properties[{}]", Path, Index) : std::string{};
				auto Stored = Tag.DeclaringType;
				auto* Class = Normalize.Class(Tag.DeclaringType);
				DStructBase* Owner = Class ? static_cast<DStructBase*>(Class) : Normalize.Struct(Tag.DeclaringType);
				Record(std::move(Stored), Tag.DeclaringType,
					Class ? Identity::Class : Identity::Struct, Location::Schema, FieldPath);
				Stored = Tag.FieldName;
				Normalize.Field(Owner, Tag.FieldName);
				Record(std::move(Stored), Tag.FieldName, Identity::Property, Location::Schema, FieldPath);
				if (!Seen.emplace(Tag.DeclaringType, Tag.FieldName).second) return false;
				Tag.Type = RemapType(Tag.Type, [&](K Kind, std::string& Name) {
					const auto Original = Name;
					if (Kind == K::Enum) Normalize.Enum(Name);
					else if (Kind == K::Struct) Normalize.Struct(Name);
					else Normalize.Class(Name);
					Record(Original, Name, Kind == K::Enum ? Identity::Enum : Kind == K::Struct
						? Identity::Struct : Identity::Class, Location::TypeDescriptor, FieldPath);
				});
				if (Tag.Type.IsEmpty() || !Self(Self, Tag.Value, FieldPath)) return false;
			}
			if constexpr (requires { Value.Elements; })
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!Self(Self, Value.Elements[Index], OutEvidence ? std::format("{}[{}]", Path, Index) : std::string{}))
						return false;
			return true;
		};
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			auto& Export = Linker.Exports[Index];
			auto Stored = Export.ClassName;
			Normalize.Class(Export.ClassName);
			const std::string Path = std::format("objects[{}]", Index);
			Record(std::move(Stored), Export.ClassName, Identity::Class, Location::ObjectRecord, Path + ".class");
			if (!Visit(Visit, Export, Path))
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
					"Property tags have invalid types or duplicate identities after name resolution."});
		}
		for (auto& Asset : Linker.Metadata.TopLevelAssets) Normalize.Class(Asset.AssetClassName);
		for (auto& Import : Linker.Imports) Normalize.Class(Import.ClassName);
		std::ranges::sort(Evidence, [](const auto& Left, const auto& Right) {
			return std::tie(Left.Location, Left.LogicalPath, Left.Kind, Left.StoredIdentity, Left.CurrentIdentity)
				< std::tie(Right.Location, Right.LogicalPath, Right.Kind, Right.StoredIdentity, Right.CurrentIdentity);
		});
		OutCount = Count;
		if (OutEvidence) *OutEvidence = std::move(Evidence);
		return {};
	}

}
