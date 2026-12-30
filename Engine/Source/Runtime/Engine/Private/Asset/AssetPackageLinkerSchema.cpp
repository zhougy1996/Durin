#include "AssetPackageLinkerSchema.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/PackageTypeSignature.h"

namespace Durin::AssetPrivate::LinkerSchema
{
	namespace
	{
		using FType = ObjectPackage::FPropertyTypeName;
		using K = ObjectPackage::EValueKind;
		using G = DurinCodeGen::EPropertyGenFlags;

		auto ElementType(FType Type) -> FType
		{
			while (Type.GetKind() == K::FixedArray) Type = Type.GetParameter(0);
			return Type;
		}
	}

	auto TypeKind(ObjectPackage::FPropertyTypeName Type)
		-> DurinCodeGen::EPropertyGenFlags
	{
		if (Type.IsEmpty()) return G::None;
		Type = ElementType(Type);
		switch (Type.GetKind())
		{
		case ObjectPackage::EValueKind::Bool: return G::Bool;
		case ObjectPackage::EValueKind::I8: return G::Int8;
		case ObjectPackage::EValueKind::I16: return G::Int16;
		case ObjectPackage::EValueKind::I32: return G::Int32;
		case ObjectPackage::EValueKind::I64: return G::Int64;
		case ObjectPackage::EValueKind::U8: return G::UInt8;
		case ObjectPackage::EValueKind::U16: return G::UInt16;
		case ObjectPackage::EValueKind::U32: return G::UInt32;
		case ObjectPackage::EValueKind::U64: return G::UInt64;
		case ObjectPackage::EValueKind::F32: return G::Float;
		case ObjectPackage::EValueKind::F64: return G::Double;
		case ObjectPackage::EValueKind::String: return G::String;
		case ObjectPackage::EValueKind::Name: return G::Name;
		case ObjectPackage::EValueKind::Guid: return G::Guid;
		case ObjectPackage::EValueKind::Enum: return G::Enum;
		case ObjectPackage::EValueKind::Intrinsic:
		case ObjectPackage::EValueKind::Struct: return G::Struct;
		case ObjectPackage::EValueKind::Array: return G::Array;
		case ObjectPackage::EValueKind::Map: return G::Map;
		case ObjectPackage::EValueKind::HardReference: return G::Object;
		case ObjectPackage::EValueKind::SoftReference: return G::SoftObject;
		case ObjectPackage::EValueKind::Byte: return G::Byte;
		case ObjectPackage::EValueKind::Bytes: return G::Blob;
		case ObjectPackage::EValueKind::BulkData: return G::BulkData;
		case ObjectPackage::EValueKind::FixedArray: break;
		}
		return G::None;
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
		if (Type.IsEmpty()) return "Invalid";
		Type = ElementType(Type);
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
		case ObjectPackage::EValueKind::String: return std::format("{}:v1", uint32(G::String));
		case ObjectPackage::EValueKind::Name: return std::format("{}:v1", uint32(G::Name));
		case ObjectPackage::EValueKind::Guid: return std::format("{}:v1", uint32(G::Guid));
		case ObjectPackage::EValueKind::Byte: return std::format("{}:v1", uint32(G::Byte));
		case ObjectPackage::EValueKind::Bytes: return std::format("{}:v1", uint32(G::Blob));
		case ObjectPackage::EValueKind::BulkData: return std::format("{}:v1", uint32(G::BulkData));
		default: return std::format("{}:{}", uint32(TypeKind(Type)), TypeWidth(Type.GetKind()));
		}
	}
	namespace
	{
		auto MatchesName(FName Name, std::string_view Stored) -> bool
		{
			return Name.HasNumber() ? Name.ToString() == Stored : Name.GetPlainNameView() == Stored;
		}

		enum class EBinding { Native, Reflected, ReflectedMapPart };

		auto MatchesType(FType Expected, FType Stored, EBinding Binding) -> bool
		{
			if (Expected.IsEmpty() || Stored.IsEmpty()) return false;
			if (Expected == Stored) return true;
			const K Kind = Expected.GetKind();
			const K Actual = Stored.GetKind();
			if (Kind != Actual)
			{
				if (Kind == K::Struct && Actual == K::Intrinsic)
					return Expected.GetQualifiedName() == IntrinsicName(Stored.GetNumericParameter());
				// Earlier v19 writers erased these reflected leaf identities. The load
				// archive still requires exactly one byte or a zero-or-one Boolean.
				return (Binding != EBinding::Native && Kind == K::Byte && Actual == K::Bytes)
					|| (Binding == EBinding::ReflectedMapPart && Kind == K::Bool && Actual == K::U8);
			}
			switch (Kind)
			{
			case K::FixedArray:
				if (Expected.GetNumericParameter() != Stored.GetNumericParameter()) return false;
				[[fallthrough]];
			case K::Array: case K::Map:
			{
				const auto Child = Binding == EBinding::Native ? EBinding::Native
					: Kind == K::Map ? EBinding::ReflectedMapPart : EBinding::Reflected;
				for (int32 I = 0; I < Expected.GetParameterCount(); ++I)
					if (!MatchesType(Expected.GetParameter(I), Stored.GetParameter(I), Child)) return false;
				return true;
			}
			case K::HardReference: case K::SoftReference:
				return (Expected.GetQualifiedName().empty() || Expected.GetQualifiedName() == "DObject")
					&& (Stored.GetQualifiedName().empty() || Stored.GetQualifiedName() == "DObject");
			default: return false;
			}
		}

		auto MatchesProperty(FProperty* Property, FType Type) -> bool
		{
			return MatchesReflectedType(PackagePrivate::MakePackageType(*Property), Type);
		}
	}

	auto MatchesReflectedType(FType Expected, FType Stored) -> bool
	{
		return MatchesType(Expected, Stored, EBinding::Reflected);
	}

	auto MatchesNativeType(const FArchiveLogicalTypeDescriptor& Input, FType Type) -> bool
	{
		const auto Expected = PackagePrivate::MakePackageType(Input);
		if (!Expected || Type.IsEmpty()) return false;
		// Unversioned top-level native structs predate explicit version checks.
		if (Type.GetKind() == K::Struct && Expected->GetKind() == K::Struct && !Type.GetNumericParameter())
			return Expected->GetQualifiedName() == Type.GetQualifiedName();
		return MatchesType(*Expected, Type, EBinding::Native);
	}

	auto ResolvePropertyForLoad(DStructBase* Owner, const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding
	{
		if (Tag.bNative) return {EPropertyLoadRoute::Native};
		if (!Owner) return {};
		FProperty* Current = Owner->FindPropertyByName(FName(Tag.FieldName), EPropertyScope::DeclaredOnly);
		if (Current && !Current->IsDeprecated() && MatchesProperty(Current, Tag.Type))
			return {EPropertyLoadRoute::Current, Current};
		FProperty* Match = nullptr;
		bool bAmbiguous = false;
		bool bHistoricalIdentity = false;
		Owner->ForEachProperty([&](FProperty* Property) {
			const auto* Route = Property ? Property->GetDeprecation() : nullptr;
			if (!Route || !MatchesName(Route->HistoricalName, Tag.FieldName)) return;
			bHistoricalIdentity = true;
			if (!MatchesProperty(Property, Tag.Type)) return;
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
