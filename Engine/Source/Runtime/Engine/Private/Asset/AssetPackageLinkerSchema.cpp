#include "AssetPackageLinkerSchema.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"

namespace Durin::AssetPrivate::LinkerSchema
{
	namespace
	{
		using FType = FPropertyTypeName;
		using K = EPropertyTypeKind;
		using G = DurinCodeGen::EPropertyGenFlags;

		auto ElementType(FType Type) -> FType
		{
			while (Type.GetKind() == K::FixedArray) Type = Type.GetParameter(0);
			return Type;
		}
	}

	auto TypeKind(FPropertyTypeName Type)
		-> DurinCodeGen::EPropertyGenFlags
	{
		if (Type.IsEmpty()) return G::None;
		Type = ElementType(Type);
		switch (Type.GetKind())
		{
		case EPropertyTypeKind::Bool: return G::Bool;
		case EPropertyTypeKind::I8: return G::Int8;
		case EPropertyTypeKind::I16: return G::Int16;
		case EPropertyTypeKind::I32: return G::Int32;
		case EPropertyTypeKind::I64: return G::Int64;
		case EPropertyTypeKind::U8: return G::UInt8;
		case EPropertyTypeKind::U16: return G::UInt16;
		case EPropertyTypeKind::U32: return G::UInt32;
		case EPropertyTypeKind::U64: return G::UInt64;
		case EPropertyTypeKind::F32: return G::Float;
		case EPropertyTypeKind::F64: return G::Double;
		case EPropertyTypeKind::String: return G::String;
		case EPropertyTypeKind::Name: return G::Name;
		case EPropertyTypeKind::Guid: return G::Guid;
		case EPropertyTypeKind::Enum: return G::Enum;
		case EPropertyTypeKind::Intrinsic:
		case EPropertyTypeKind::Struct: return G::Struct;
		case EPropertyTypeKind::Array: return G::Array;
		case EPropertyTypeKind::Map: return G::Map;
		case EPropertyTypeKind::HardReference: return G::Object;
		case EPropertyTypeKind::SoftReference: return G::SoftObject;
		case EPropertyTypeKind::Byte: return G::Byte;
		case EPropertyTypeKind::Bytes: return G::Blob;
		case EPropertyTypeKind::BulkData: return G::BulkData;
		case EPropertyTypeKind::FixedArray: break;
		}
		return G::None;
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

	auto TypeSignature(FPropertyTypeName Type) -> std::string
	{
		if (Type.IsEmpty()) return "Invalid";
		Type = ElementType(Type);
		switch (Type.GetKind())
		{
		case EPropertyTypeKind::Array:
			return std::format("Array<{}>", TypeSignature(Type.GetParameter(0)));
		case EPropertyTypeKind::Map:
			return std::format("Map<{},{}>", TypeSignature(Type.GetParameter(0)), TypeSignature(Type.GetParameter(1)));
		case EPropertyTypeKind::HardReference:
			return std::format("Object:{}:true", Type.GetQualifiedName().empty() ? "DObject" : Type.GetQualifiedName());
		case EPropertyTypeKind::SoftReference:
			return std::format("SoftObject:{}:v1", Type.GetQualifiedName().empty() ? "DObject" : Type.GetQualifiedName());
		case EPropertyTypeKind::Enum:
			return std::format("Enum:{}:{}", Type.GetQualifiedName(), Type.GetScalarWidth());
		case EPropertyTypeKind::Struct: return std::format("Struct<{}>", Type.GetQualifiedName());
		case EPropertyTypeKind::Intrinsic: return std::format("Struct<{}>", IntrinsicName(Type.GetNumericParameter()));
		case EPropertyTypeKind::String: return std::format("{}:v1", uint32(G::String));
		case EPropertyTypeKind::Name: return std::format("{}:v1", uint32(G::Name));
		case EPropertyTypeKind::Guid: return std::format("{}:v1", uint32(G::Guid));
		case EPropertyTypeKind::Byte: return std::format("{}:v1", uint32(G::Byte));
		case EPropertyTypeKind::Bytes: return std::format("{}:v1", uint32(G::Blob));
		case EPropertyTypeKind::BulkData: return std::format("{}:v1", uint32(G::BulkData));
		default: return std::format("{}:{}", uint32(TypeKind(Type)), Type.GetScalarWidth());
		}
	}
	namespace
	{
		auto MatchesName(FName Name, std::string_view Stored) -> bool
		{
			return Name.HasNumber() ? Name.ToString() == Stored : Name.GetPlainNameView() == Stored;
		}
	}

	auto MatchesType(FType Expected, FType Stored) -> bool
	{
		if (Expected.IsEmpty() || Stored.IsEmpty()) return false;
		if (Expected == Stored) return true;
		const K Kind = Expected.GetKind();
		const K Actual = Stored.GetKind();
		if (Kind != Actual)
		{
			if (Kind == K::Struct && Actual == K::Intrinsic && Expected.GetNumericParameter() == 0)
				return Expected.GetQualifiedName() == IntrinsicName(Stored.GetNumericParameter());
			return false;
		}
		switch (Kind)
		{
		case K::FixedArray:
			if (Expected.GetNumericParameter() != Stored.GetNumericParameter()) return false;
			[[fallthrough]];
		case K::Array: case K::Map:
		{
			for (int32 I = 0; I < Expected.GetParameterCount(); ++I)
				if (!MatchesType(Expected.GetParameter(I), Stored.GetParameter(I))) return false;
			return true;
		}
		case K::HardReference: case K::SoftReference:
			return (Expected.GetQualifiedName().empty() || Expected.GetQualifiedName() == "DObject")
				&& (Stored.GetQualifiedName().empty() || Stored.GetQualifiedName() == "DObject");
		default: return false;
		}
	}

	auto ResolvePropertyForLoad(DStructBase* Owner, const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding
	{
		if (Tag.bNative) return {EPropertyLoadRoute::Native};
		if (!Owner) return {};
		FProperty* Current = Owner->FindPropertyByName(FName(Tag.FieldName), EPropertyScope::DeclaredOnly);
		if (Current && !Current->IsDeprecated() && MatchesType(Current->GetTypeName(), Tag.Type))
			return {EPropertyLoadRoute::Current, Current};
		FProperty* Match = nullptr;
		bool bAmbiguous = false;
		bool bHistoricalIdentity = false;
		Owner->ForEachProperty([&](FProperty* Property) {
			const auto HistoricalName = Property->GetDeprecatedName();
			if (!HistoricalName || !MatchesName(*HistoricalName, Tag.FieldName)) return;
			bHistoricalIdentity = true;
			if (!MatchesType(Property->GetTypeName(), Tag.Type)) return;
			if (Match) bAmbiguous = true;
			else Match = Property;
		}, EPropertyScope::DeclaredOnly);
		if (Match && !bAmbiguous) return {EPropertyLoadRoute::Deprecated, Match};
		if (!Current && !bHistoricalIdentity) return {EPropertyLoadRoute::Removed};
		return {EPropertyLoadRoute::Incompatible};
	}

	auto FLoadSchema::FindOwner(FName Name) -> DStructBase*
	{
		if (Types)
		{
			const auto It = Types->find(Name);
			return It == Types->end() ? nullptr : It->second;
		}
		if (Name != LastOwnerName)
		{
			LastOwnerName = Name;
			LastOwner = FindClassByQualifiedName(Name);
			if (!LastOwner) LastOwner = FindStructByQualifiedName(Name);
		}
		return LastOwner;
	}

	auto FIdentityNormalizer::Class(std::string& Name) -> DClass*
	{
		const auto [It, Added] = Classes.try_emplace(Name);
		if (Added)
		{
			It->second = FindClassBySerializedName(FName(Name));
			if (It->second) Bound.emplace(It->second->GetQualifiedName(), It->second);
		}
		if (It->second) Name = It->second->GetQualifiedName().ToString();
		return It->second;
	}
	auto FIdentityNormalizer::Struct(std::string& Name) -> DStruct*
	{
		const auto [It, Added] = Structs.try_emplace(Name);
		if (Added)
		{
			It->second = FindStructBySerializedName(FName(Name));
			if (It->second) Bound.emplace(It->second->GetQualifiedName(), It->second);
		}
		if (It->second) Name = It->second->GetQualifiedName().ToString();
		return It->second;
	}
	auto FIdentityNormalizer::Enum(std::string& Name) -> void
	{
		const auto [It, Added] = Enums.try_emplace(Name);
		if (Added) It->second = FindEnumBySerializedName(FName(Name));
		if (It->second) Name = It->second->GetQualifiedName().ToString();
	}
	auto FIdentityNormalizer::Field(DStructBase* Owner, std::string& Name) -> void
	{
		if (!Owner) return;
		auto& Names = FieldNames[Owner];
		const auto [It, Added] = Names.try_emplace(Name);
		if (Added) It->second = Owner->FindPropertyBySerializedName(FName(Name), EPropertyScope::DeclaredOnly);
		if (It->second) Name = It->second->NamePrivate.ToString();
	}

	auto FIdentityNormalizer::Record(const std::string& Stored, const std::string& Current,
		EAssetReflectedIdentityKind Kind, EAssetSerializedIdentityLocation Where, const std::string& Path) -> void
	{
		if (Stored == Current) return;
		++Count;
		if (Audit) Audit->CanonicalizationEvidence.push_back({Package, Stored, Current, Kind, Where, Path});
	}

	auto FIdentityNormalizer::ExportClass(std::string& Name, size_t Index) -> DClass*
	{
		const auto Stored = Name;
		auto* Result = Class(Name);
		Record(Stored, Name, EAssetReflectedIdentityKind::Class, EAssetSerializedIdentityLocation::ObjectRecord,
			Audit ? std::format("objects[{}].class", Index) : std::string{});
		return Result;
	}

	auto FIdentityNormalizer::NormalizeTag(ObjectPackage::FPropertyTag& Tag, const std::string* FieldPath) -> DClass*
	{
		auto Stored = Tag.DeclaringType;
		auto* DeclaringClass = Class(Tag.DeclaringType);
		DStructBase* Owner = DeclaringClass ? static_cast<DStructBase*>(DeclaringClass) : Struct(Tag.DeclaringType);
		if (FieldPath) Record(Stored, Tag.DeclaringType,
			DeclaringClass ? EAssetReflectedIdentityKind::Class : EAssetReflectedIdentityKind::Struct, EAssetSerializedIdentityLocation::Schema, *FieldPath);
		Stored = Tag.FieldName;
		if (!Tag.bNative) Field(Owner, Tag.FieldName);
		if (FieldPath) Record(Stored, Tag.FieldName, EAssetReflectedIdentityKind::Property, EAssetSerializedIdentityLocation::Schema, *FieldPath);
		Tag.Type = RemapType(Tag.Type, [&](K Kind, std::string& Name) {
			const auto Original = Name;
			if (Kind == K::Enum) Enum(Name);
			else if (Kind == K::Struct) Struct(Name);
			else Class(Name);
			if (FieldPath) Record(Original, Name, Kind == K::Enum ? EAssetReflectedIdentityKind::Enum : Kind == K::Struct
				? EAssetReflectedIdentityKind::Struct : EAssetReflectedIdentityKind::Class, EAssetSerializedIdentityLocation::TypeDescriptor, *FieldPath);
		});
		return DeclaringClass;
	}

	auto FIdentityNormalizer::Finish(ObjectPackage::FLinkerTables& Linker) -> void
	{
		for (auto& Asset : Linker.Metadata.TopLevelAssets) Class(Asset.AssetClassName);
		for (auto& Import : Linker.Imports) Class(Import.ClassName);
	}
}
