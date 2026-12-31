#include "Asset/References.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageLinkerSchema.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/CanonicalMapKey.h"
#include "DObject/PackageLinker.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin
{
	namespace
	{

		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError>
		{
			return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)});
		}

	constexpr uint32 MaximumReferenceContainerDepth = 4;
	constexpr uint64 MaximumReferencesPerPackage = 100000;
	constexpr uint64 MaximumReferenceDisplayRouteBytes = 4 * 1024;
	constexpr uint64 MaximumReferenceRouteTokenBytes = 1024 * 1024;

	// Structs may contain native fields absent from the reflection catalog.
	auto MayContainReferences(FPropertyTypeName Type) -> bool
	{
		using K = EPropertyTypeKind;
		switch (Type.GetKind())
		{
		case K::Struct:
		case K::HardReference:
		case K::SoftReference:
			return true;
		case K::FixedArray:
		case K::Array:
			return MayContainReferences(Type.GetParameter(0));
		case K::Map:
			return MayContainReferences(Type.GetParameter(1));
		default:
			return false;
		}
	}

	auto CompareReferenceRoute(
		std::span<const FAssetReferenceRouteSegment> Left,
		std::span<const FAssetReferenceRouteSegment> Right) -> int
	{
		const size_t Count = std::min(Left.size(), Right.size());
		for (size_t Index = 0; Index < Count; ++Index)
		{
			if (Left[Index].Kind != Right[Index].Kind)
				return static_cast<uint8>(Left[Index].Kind) < static_cast<uint8>(Right[Index].Kind) ? -1 : 1;
			if (Left[Index].Kind == EAssetReferenceRouteKind::MapValue)
			{
				if (Left[Index].MapKeyToken != Right[Index].MapKeyToken)
					return std::ranges::lexicographical_compare(
						Left[Index].MapKeyToken, Right[Index].MapKeyToken) ? -1 : 1;
			}
			else if (Left[Index].Kind == EAssetReferenceRouteKind::StructField)
			{
				const auto LeftField = std::tie(
					Left[Index].DeclaringType, Left[Index].FieldName);
				const auto RightField = std::tie(
					Right[Index].DeclaringType, Right[Index].FieldName);
				if (LeftField != RightField) return LeftField < RightField ? -1 : 1;
			}
			else if (Left[Index].Index != Right[Index].Index)
				return Left[Index].Index < Right[Index].Index ? -1 : 1;
		}
		if (Left.size() == Right.size()) return 0;
		return Left.size() < Right.size() ? -1 : 1;
	}

	auto AssetReferenceLessImpl(
		const FAssetReferenceEdge& Left,
		const FAssetReferenceEdge& Right) -> bool
	{
		const auto LeftKey = std::tuple(
			Left.TargetPath.ToString(), Left.SourcePackage.GetView(), Left.SourceObjectId,
			std::string_view(Left.DeclaringType), std::string_view(Left.FieldName), Left.Kind);
		const auto RightKey = std::tuple(
			Right.TargetPath.ToString(), Right.SourcePackage.GetView(), Right.SourceObjectId,
			std::string_view(Right.DeclaringType), std::string_view(Right.FieldName), Right.Kind);
		if (LeftKey != RightKey) return LeftKey < RightKey;
		return CompareReferenceRoute(Left.Route, Right.Route) < 0;
	}

	auto AppendMapTokenDisplay(std::string& Path, FByteView Token) -> void
	{
		Path.append("[key:");
		for (const std::byte Byte : Token)
			Path.append(std::format("{:02x}", std::to_integer<uint32>(Byte)));
		Path.push_back(']');
	}

	struct FReferenceExtractionContext
	{
		const FPackagePath& SourcePackage;
		const FAssetPackageFingerprint& Fingerprint;
		uint64 ObjectId;
		const std::string& ClassName;
		std::string_view DeclaringType;
		std::string_view FieldName;
		EAssetReferenceKind ObjectKind = EAssetReferenceKind::HardObject;
		std::vector<FAssetReferenceEdge>& References;
		bool bEditorOnly = false;
	};

	static auto ResolveInternalTarget(const FPackagePath& Source, std::string Relative, FSoftObjectPath& Target) -> bool
	{
		const auto Separator = Relative.find('/');
		std::ranges::replace(Relative, '/', '.');
		if (Separator != std::string::npos) Relative[Separator] = ':';
		return FSoftObjectPath::TryCreate(Source.ToString() + "." + Relative, Target);
	}

	static auto AppendReference(const FReferenceExtractionContext& Context,
		const std::vector<FAssetReferenceRouteSegment>& Route, const std::string& PropertyPath,
		EAssetReferenceKind Kind, DClass* ExpectedClass, FSoftObjectPath TargetPath) -> std::expected<void, UnifiedError::FError>
	{
		if (!ExpectedClass)
			return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: {} has no expected class.", PropertyPath));
		if (PropertyPath.size() > MaximumReferenceDisplayRouteBytes)
			return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDisplayRouteExceeded: display route exceeds 4 KiB.");
		if (Context.References.size() >= MaximumReferencesPerPackage)
			return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexOccurrenceExceeded: package exceeds 100,000 occurrences.");
		Context.References.push_back({
			.SourcePackage = Context.SourcePackage,
			.SourceFingerprint = Context.Fingerprint,
			.SourceObjectId = Context.ObjectId,
			.SourceClass = Context.ClassName,
			.DeclaringType = std::string(Context.DeclaringType),
			.FieldName = std::string(Context.FieldName),
			.Kind = Kind,
			.ExpectedClass = ExpectedClass->GetQualifiedName().ToString(),
			.TargetPath = std::move(TargetPath),
			.Route = Route,
			.DisplayRoute = PropertyPath, .bEditorOnly = Context.bEditorOnly});
		return {};
	}


	}

	namespace
	{
		using FReferenceResult = std::expected<void, UnifiedError::FError>;
		using namespace AssetPrivate::LinkerSchema;

		auto NativeClass(FPropertyTypeName Type) -> DClass*
		{
			const auto& Name = Type.GetQualifiedName();
			return Name.empty() || Name == "DObject" ? DObject::StaticClass() : FindClassBySerializedName(FName(Name));
		}

		struct FLinkerReferenceReader
		{
			const ObjectPackage::FLinkerTables& Linker;
			bool bIncludeInternal;
			std::vector<FAssetReferenceRouteSegment> Route;

			auto VisitTag(DStructBase* Owner, const ObjectPackage::FPropertyTag& Tag,
				FReferenceExtractionContext Context, const std::string& Path, uint32 Depth) -> FReferenceResult
			{
				const auto Binding = ResolvePropertyForLoad(Owner, Tag);
				if (Binding.Route == EPropertyLoadRoute::Removed && !Linker.Metadata.Summary.bCooked) return {};
				auto* Property = Binding.Property;
				if (Binding.Route == EPropertyLoadRoute::Native)
					return Visit(nullptr, Tag.Type, Tag.Value, Context, Path, Depth);
				if (!Property)
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: {}::{} has incompatible metadata.", Tag.DeclaringType, Path));
				if (Property->HasAnyPropertyFlags(EPropertyFlags::Transient)) return {};
				return Visit(Property, Tag.Type, Tag.Value, Context, Path, Depth);
			}

			auto Visit(FProperty* Property, FPropertyTypeName Type, const ObjectPackage::FSerializedValue& Value,
				FReferenceExtractionContext Context, const std::string& Path, uint32 Depth) -> FReferenceResult
			{
				using K = EPropertyTypeKind;
				if (!MayContainReferences(Type)) return {};
				if (Path.size() > MaximumReferenceDisplayRouteBytes || Depth > MaximumReferenceContainerDepth)
					return Error(PackageReadErrors::CorruptFile, "AssetReferenceIndexRouteExceeded: reference route exceeds limits.");
				Context.bEditorOnly |= bIncludeInternal && Property && Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
				switch (Type.GetKind())
				{
				case K::HardReference:
				{
					if (Value.Reference.IsNull()) return {};
					const auto* Reference = CastField<FObjectPropertyBase>(Property);
					const auto* Object = CastField<FObjectProperty>(Reference);
					if (Property && !(Object ? Object->IsObjectPtrWrapper() : Property->IsA<FWeakObjectProperty>()))
						return Error(AssetLoadErrors::UnsupportedProperty, "AssetReferenceSchemaMismatch: raw object pointers are unsupported.");
					FSoftObjectPath Target;
					if (Value.Reference.IsExport())
					{
						if (!bIncludeInternal) return {};
						std::string Relative;
						if (!Linker.TryResolvePath(Value.Reference, Relative) || !ResolveInternalTarget(Context.SourcePackage, std::move(Relative), Target))
							return Error(AssetLoadErrors::InvalidObjectGraph, "AssetReferenceInternalObject: missing target.");
					}
					else
					{
						const ObjectPackage::FPackageImport* Import = nullptr;
						if (!Linker.TryGetImport(Value.Reference, Import))
							return Error(AssetLoadErrors::InvalidObjectGraph, "AssetReferenceImport: missing target.");
						Target = Import->ObjectPath;
					}
					return AppendReference(Context, Route, Path, Context.ObjectKind, Reference ? Reference->GetReferencedClass() : NativeClass(Type), std::move(Target));
				}
				case K::SoftReference:
				{
					if (Value.Text.empty()) return {};
					FSoftObjectPath Target;
					if (!FSoftObjectPath::TryCreate(Value.Text, Target))
						return Error(AssetLoadErrors::InvalidPath, std::format("SoftReferenceInvalidPath: {} has an invalid path.", Path));
					return AppendReference(Context, Route, Path, EAssetReferenceKind::SoftObject,
						Property ? static_cast<FSoftObjectProperty*>(Property)->GetReferencedClass() : NativeClass(Type), std::move(Target));
				}
				case K::Struct:
				{
					auto* Struct = Property ? static_cast<FStructProperty*>(Property)->GetStruct() : FindStructBySerializedName(FName(Type.GetQualifiedName()));
					for (const auto& Field : Value.Properties)
					{
						if (Field.DeclaringType != Type.GetQualifiedName()) continue;
						Route.push_back({.Kind = EAssetReferenceRouteKind::StructField,
							.DeclaringType = Field.DeclaringType, .FieldName = Field.FieldName});
						auto Result = VisitTag(Struct, Field, Context, Path + "." + Field.FieldName, Depth);
						Route.pop_back();
						if (!Result) return Result;
					}
					return {};
				}
				case K::FixedArray:
				case K::Array:
				{
					const bool Fixed = Type.GetKind() == K::FixedArray;
					auto* Inner = Fixed || !Property ? Property : static_cast<FArrayProperty*>(Property)->GetInner();
					for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					{
						Route.push_back({.Kind = Fixed ? EAssetReferenceRouteKind::FixedArray : EAssetReferenceRouteKind::ArrayElement, .Index = Index});
						auto Result = Visit(Inner, Type.GetParameter(0), Value.Elements[Index], Context,
							Fixed ? std::format("{}[fixed:{}]", Path, Index) : std::format("{}[{}]", Path, Index), Depth + 1);
						Route.pop_back();
						if (!Result) return Result;
					}
					return {};
				}
				case K::Map:
				{
					auto* Map = static_cast<FMapProperty*>(Property);
					for (size_t Index = 0; Index < Value.Elements.size(); Index += 2)
					{
						FByteBuffer Token;
						if (!ObjectPackage::BuildCanonicalMapKeyToken(Type.GetParameter(0), Value.Elements[Index], Token)
							|| Token.size() > MaximumReferenceRouteTokenBytes)
							return Error(PackageReadErrors::CorruptFile, "AssetReferenceIndexRouteToken: invalid Map key token.");
						std::string Child = Path;
						AppendMapTokenDisplay(Child, Token);
						Route.push_back({.Kind = EAssetReferenceRouteKind::MapValue, .MapKeyToken = std::move(Token)});
						auto Result = Visit(Map ? Map->GetValueProp() : nullptr, Type.GetParameter(1), Value.Elements[Index + 1], Context, Child, Depth + 1);
						Route.pop_back();
						if (!Result) return Result;
					}
					return {};
				}
				default:
					if (!Property) return {};
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: unsupported reference type at {}.", Path));
				}
			}
		};
	}

	auto AssetPrivate::TaggedPackage::ExtractReferences(const ObjectPackage::FLinkerTables& Linker,
		const FAssetPackageFingerprint& Fingerprint, std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal)
		-> std::expected<void, UnifiedError::FError>
	{
		OutReferences.clear();
		const auto& Source = Linker.Metadata.PackagePath;
		if (!Source.IsValid() || Linker.Exports.empty())
			return Error(AssetLoadErrors::InvalidObjectGraph, "AssetReferenceIndexInvalidPackage: missing package identity or exports.");
		for (const auto& Asset : Linker.Metadata.TopLevelAssets)
		{
			const ObjectPackage::FPackageExport* Export = nullptr;
			if (!Linker.TryGetExport(Asset.Export, Export) || !Export->Outer.IsNull()
				|| Export->ObjectName != Asset.AssetPath.GetAssetName() || Export->ClassName != Asset.AssetClassName)
				return Error(AssetLoadErrors::TypeMismatch, "AssetReferenceIndexRuntimeTypeMismatch: asset and export differ.");
		}
		std::vector<FAssetReferenceEdge> References;
		FLinkerReferenceReader Reader{Linker, bIncludeInternal};
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			const auto& Export = Linker.Exports[Index];
			auto* Class = FindClassByQualifiedName(FName(Export.ClassName));
			if (!Class)
				return Error(AssetLoadErrors::UnknownClass, std::format("AssetReferenceIndexUnknownClass: {} is unavailable.", Export.ClassName));
			for (const auto& Tag : Export.Properties)
			{
				auto* Owner = FindClassByQualifiedName(FName(Tag.DeclaringType));
				if (!Tag.bNative && (!Owner || !Class->IsChildOf(Owner)))
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: invalid owner {}.", Tag.DeclaringType));
				FReferenceExtractionContext Context{
					.SourcePackage = Source, .Fingerprint = Fingerprint, .ObjectId = Index + 1,
					.ClassName = Export.ClassName, .DeclaringType = Tag.DeclaringType, .FieldName = Tag.FieldName,
					.ObjectKind = Export.ClassName == "Durin::DAssetRedirector" ? EAssetReferenceKind::Redirect : EAssetReferenceKind::HardObject,
					.References = References};
				if (auto Result = Reader.VisitTag(Owner, Tag, Context, Tag.FieldName, 0); !Result) return Result;
			}
		}
		std::ranges::sort(References, &AssetReferenceLess);
		OutReferences = std::move(References);
		return {};
	}

	auto AssetReferenceLess(const FAssetReferenceEdge& Left, const FAssetReferenceEdge& Right) -> bool
	{
		return AssetReferenceLessImpl(Left, Right);
	}
}
