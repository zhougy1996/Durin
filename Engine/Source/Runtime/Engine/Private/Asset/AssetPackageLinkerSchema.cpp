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
		case ObjectPackage::EValueKind::Byte:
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
		case ObjectPackage::EValueKind::Byte:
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

		auto MatchesClass(FName Name, FType Type) -> bool
		{
			const std::string_view Stored = Type.GetQualifiedName().empty() ? "DObject" : std::string_view(Type.GetQualifiedName());
			return Name.IsNone() ? Stored == "DObject" : MatchesName(Name, Stored);
		}

		auto MatchesStruct(FName Name, FType Type) -> bool
		{
			return MatchesName(Name, Type.GetKind() == K::Intrinsic
				? IntrinsicName(Type.GetNumericParameter()) : std::string_view(Type.GetQualifiedName()));
		}

		// Match the serialized identity, not the property's in-memory C++ representation.
		auto MatchesProperty(FProperty* Property, FType Type) -> bool
		{
			if (!Property) return false;
			// Packed numeric arrays have no per-element value objects.
			const bool Fixed = Type.GetKind() == K::FixedArray;
			if (Property->GetArrayDim() != (Fixed ? Type.GetNumericParameter() : 1)) return false;
			if (Fixed) Type = Type.GetParameter(0);
			const auto Kind = PackagePrivate::GetSerializedKind(*Property);
			if (Kind != TypeKind(Type)) return false;
			switch (Kind)
			{
			case G::Array:
				return MatchesProperty(static_cast<FArrayProperty*>(Property)->GetInner(), Type.GetParameter(0));
			case G::Map:
			{
				auto* Map = static_cast<FMapProperty*>(Property);
				return MatchesProperty(Map->GetKeyProp(), Type.GetParameter(0))
					&& MatchesProperty(Map->GetValueProp(), Type.GetParameter(1));
			}
			case G::Object:
			case G::SoftObject:
			{
				if (Kind == G::Object && Property->GetKind() != G::WeakObject && !Property->IsObjectPtrWrapper()) return false;
				const auto* Class = Property->GetReferencedClass();
				return MatchesClass(Class ? Class->GetQualifiedName() : FName{}, Type);
			}
			case G::Enum:
			{
				const auto* Enum = static_cast<FEnumProperty*>(Property)->GetEnum();
				return Enum && MatchesName(Enum->GetQualifiedName(), Type.GetQualifiedName())
					&& Property->GetElementSize() == TypeWidth(static_cast<K>(Type.GetNumericParameter()));
			}
			case G::Struct:
			{
				const auto* Struct = static_cast<FStructProperty*>(Property)->GetStruct();
				return Struct && MatchesStruct(Struct->GetQualifiedName(), Type);
			}
			default:
				const auto Width = TypeWidth(Type.GetKind());
				return !Width || Width == Property->GetElementSize();
			}
		}
	}

	auto MatchesNativeType(const FArchiveLogicalTypeDescriptor& Input, FType Type) -> bool
	{
		const auto& Native = PackagePrivate::UnwrapFixed(Input);
		Type = ElementType(Type);
		if (PackagePrivate::GetNativeKind(Native) != TypeKind(Type)) return false;
		// Child types have no independent field entry at which to check their version.
		auto MatchesParameter = [&](const auto& Child, int32 Index) {
			if (!Child) return false;
			const auto Parameter = Type.GetParameter(Index);
			if (Parameter.GetKind() == K::Struct && Parameter.GetNumericParameter() != Child->NativeFieldVersion)
				return false;
			return MatchesNativeType(*Child, Parameter);
		};
		using E = FArchiveLogicalTypeDescriptor::EKind;
		switch (Native.Kind)
		{
		case E::Array: return MatchesParameter(Native.ElementType, 0);
		case E::Map: return MatchesParameter(Native.KeyType, 0) && MatchesParameter(Native.ValueType, 1);
		case E::WeakObject:
		case E::Object:
		case E::SoftObject: return MatchesClass(Native.QualifiedType, Type);
		case E::Struct: return MatchesStruct(Native.QualifiedType, Type);
		case E::Enum:
			return MatchesName(Native.QualifiedType, Type.GetQualifiedName())
				&& Native.BitWidth == 8 * TypeWidth(static_cast<K>(Type.GetNumericParameter()));
		case E::Scalar: return Native.BitWidth == 8 * TypeWidth(Type.GetKind());
		default: return true;
		}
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

	auto FLoadSchema::Resolve(const ObjectPackage::FPropertyTag& Tag) -> FPropertyLoadBinding
	{
		if (Tag.bNative) return {EPropertyLoadRoute::Native};
		const auto Key = std::tie(Tag.DeclaringType, Tag.FieldName, Tag.Type);
		if (const auto It = Bindings.find(Key); It != Bindings.end()) return It->second;
		auto* Owner = FindOwner(FName(Tag.DeclaringType));
		if (!Owner) return {};
		return Bindings.emplace(Key, ResolvePropertyForLoad(Owner, Tag)).first->second;
	}

	namespace
	{
		// Keep only canonical identities after normalizing stored aliases.
		class FIdentityNormalizer
		{
		public:
			explicit FIdentityNormalizer(FBoundTypes& Bound) : Bound(Bound) {}
			auto Class(std::string& Name) -> DClass*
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
			auto Struct(std::string& Name) -> DStruct*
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
			FBoundTypes& Bound;
			std::unordered_map<std::string, DClass*> Classes;
			std::unordered_map<std::string, DStruct*> Structs;
			std::unordered_map<std::string, DEnum*> Enums;
			std::map<DStructBase*, std::unordered_map<std::string, FProperty*>> FieldNames;
		};
	}

	auto FLoadSchema::FixupSerializedNames(ObjectPackage::FLinkerTables& Linker, size_t& NextExport,
		std::chrono::steady_clock::time_point Deadline,
		uint64& OutCount, std::vector<FAssetCanonicalizationEvidence>* OutEvidence) -> std::expected<void, Durin::UnifiedError::FError>
	{
		const auto& PackagePath = Linker.Metadata.PackagePath;
		if (!Types) Types.emplace();
		FIdentityNormalizer Normalize(*Types);
		using K = ObjectPackage::EValueKind;
		using Identity = EAssetReflectedIdentityKind;
		using Location = EAssetSerializedIdentityLocation;
		auto Record = [&](std::string Stored, const std::string& Current, Identity Kind,
			Location Where, const std::string& Path) {
			if (Stored == Current) return;
			++OutCount;
			if (OutEvidence) OutEvidence->push_back({PackagePath, std::move(Stored), Current, Kind, Where, Path});
		};
		auto Visit = [&](auto& Self, auto& Value, const std::string& Path) -> bool {
			bool bReorder = false;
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
				if (!Tag.bNative) Normalize.Field(Owner, Tag.FieldName);
				Record(std::move(Stored), Tag.FieldName, Identity::Property, Location::Schema, FieldPath);
				if (Index && TagKey(Value.Properties[Index - 1]) >= TagKey(Tag)) bReorder = true;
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
			if (bReorder)
			{
				std::ranges::sort(Value.Properties, {}, TagKey);
				if (std::ranges::adjacent_find(Value.Properties, {}, TagKey) != Value.Properties.end()) return false;
			}
			if constexpr (requires { Value.Elements; })
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!Self(Self, Value.Elements[Index], OutEvidence ? std::format("{}[{}]", Path, Index) : std::string{}))
						return false;
			return true;
		};
		while (NextExport < Linker.Exports.size())
		{
			const auto Index = NextExport++;
			auto& Export = Linker.Exports[Index];
			auto Stored = Export.ClassName;
			Normalize.Class(Export.ClassName);
			const std::string Path = std::format("objects[{}]", Index);
			Record(std::move(Stored), Export.ClassName, Identity::Class, Location::ObjectRecord, Path + ".class");
			if (!Visit(Visit, Export, Path))
				return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
					"Property tags have invalid types or duplicate identities after name resolution."});
			if (NextExport < Linker.Exports.size() && std::chrono::steady_clock::now() >= Deadline) return {};
		}
		for (auto& Asset : Linker.Metadata.TopLevelAssets) Normalize.Class(Asset.AssetClassName);
		for (auto& Import : Linker.Imports) Normalize.Class(Import.ClassName);
		if (OutEvidence) std::ranges::sort(*OutEvidence, [](const auto& Left, const auto& Right) {
			return std::tie(Left.Location, Left.LogicalPath, Left.Kind, Left.StoredIdentity, Left.CurrentIdentity)
				< std::tie(Right.Location, Right.LogicalPath, Right.Kind, Right.StoredIdentity, Right.CurrentIdentity);
		});
		return {};
	}

}
