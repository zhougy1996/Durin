#include "Asset/PackageEditing.h"
#include "Asset/References.h"
#include "AssetRegistry/Catalog.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageArchive.h"
#include "AssetPackageLinkerSchema.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/CanonicalMapKey.h"
#include "DObject/PackageLinker.h"
#include "DObject/PackageValueCodec.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Package.h"

namespace Durin
{
	using AssetPrivate::DecodeReferenceByteToolValue;

	namespace
	{

		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError>
		{
			return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)});
		}

		auto GatherObjects(
			DObject* Object,
			std::vector<DObject*>& OutObjects) -> void
		{
			if (!Object) return;
			OutObjects.push_back(Object);
			for (DObject* Inner : GDObjectArray.GetObjectsWithOuter(
				Object, EObjectQueryScope::LiveOnly))
				GatherObjects(Inner, OutObjects);
		}

	constexpr uint32 MaximumReferenceContainerDepth = 4;
	constexpr uint64 MaximumReferencesPerPackage = 100000;
	constexpr uint64 MaximumReferencesPerSnapshot = 1000000;
	constexpr uint64 MaximumReferenceDisplayRouteBytes = 4 * 1024;
	constexpr uint64 MaximumReferenceRouteTokenBytes = 1024 * 1024;

	template<typename Predicate>
	auto ContainsPropertyMatchingImpl(
		const FProperty* Property,
		const Predicate& Matches,
		std::unordered_set<const DStruct*>& VisitingStructs) -> bool
	{
		if (!Property) return false;
		if (Matches(Property)) return true;
		switch (Property->GetKind())
		{
		case DurinCodeGen::EPropertyGenFlags::Array:
			return ContainsPropertyMatchingImpl(
				static_cast<const FArrayProperty*>(Property)->GetInner(), Matches, VisitingStructs);
		case DurinCodeGen::EPropertyGenFlags::Map:
			return ContainsPropertyMatchingImpl(
				static_cast<const FMapProperty*>(Property)->GetKeyProp(), Matches, VisitingStructs)
				|| ContainsPropertyMatchingImpl(
					static_cast<const FMapProperty*>(Property)->GetValueProp(), Matches, VisitingStructs);
		case DurinCodeGen::EPropertyGenFlags::Struct:
		{
			DStruct* Struct = static_cast<const FStructProperty*>(Property)->GetStruct();
			if (!Struct || !VisitingStructs.insert(Struct).second) return false;
			bool bContainsMatch = false;
			Struct->ForEachProperty([&](FProperty* Field) {
				if (!bContainsMatch && Field && !Field->HasAnyPropertyFlags(EPropertyFlags::Transient))
					bContainsMatch = ContainsPropertyMatchingImpl(Field, Matches, VisitingStructs);
			}, EPropertyScope::DeclaredOnly);
			VisitingStructs.erase(Struct);
			return bContainsMatch;
		}
		default:
			return false;
		}
	}

	template<typename Predicate>
	auto ContainsPropertyMatching(const FProperty* Property, const Predicate& Matches) -> bool
	{
		std::unordered_set<const DStruct*> VisitingStructs;
		return ContainsPropertyMatchingImpl(Property, Matches, VisitingStructs);
	}

	auto ContainsAssetReferenceProperty(const FProperty* Property) -> bool
	{
		return ContainsPropertyMatching(Property, [](const FProperty* Candidate) {
			return Candidate->GetKind() == DurinCodeGen::EPropertyGenFlags::Object
				|| Candidate->GetKind() == DurinCodeGen::EPropertyGenFlags::SoftObject;
		});
	}

	auto ContainsSoftObjectProperty(const FProperty* Property) -> bool
	{
		return ContainsPropertyMatching(Property, [](const FProperty* Candidate) {
			return Candidate->GetKind() == DurinCodeGen::EPropertyGenFlags::SoftObject;
		});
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
		const FAssetPackageInspection* InternalInspection = nullptr;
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

	auto ExtractReferenceValue(
		FProperty* Property,
		Durin::PackagePrivate::FByteReader& Reader,
		const FReferenceExtractionContext& Context,
		std::vector<FAssetReferenceRouteSegment>& Route,
		const std::string& PropertyPath,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>;

	auto ExtractReferencePropertyValues(
		FProperty* Property,
		FByteView Payload,
		const FReferenceExtractionContext& Context,
		std::vector<FAssetReferenceRouteSegment>& Route,
		const std::string& PropertyPath,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>
	{
		Durin::PackagePrivate::FByteReader Reader{Payload};
		for (uint32 ArrayIndex = 0; ArrayIndex < Property->GetArrayDim(); ++ArrayIndex)
		{
			const bool bFixedArray = Property->GetArrayDim() > 1;
			std::string ElementPath = PropertyPath;
			if (bFixedArray)
			{
				if (ContainerDepth >= MaximumReferenceContainerDepth)
					return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDepthExceeded: fixed-array route exceeds four levels.");
				Route.push_back({
					.Kind = EAssetReferenceRouteKind::FixedArray,
					.Index = ArrayIndex});
				ElementPath.append(std::format("[fixed:{}]", ArrayIndex));
			}
			auto Result = ExtractReferenceValue(
				Property, Reader, Context, Route, ElementPath,
				ContainerDepth + (bFixedArray ? 1 : 0));
			if (bFixedArray) Route.pop_back();
			if (!Result) return Result;
		}
		if (Reader.Offset != Payload.size())
			return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferencePayloadTrailingBytes: {} has trailing bytes.", PropertyPath));
		return {};
	}

	auto ExtractReferenceValue(
		FProperty* Property,
		Durin::PackagePrivate::FByteReader& Reader,
		const FReferenceExtractionContext& InContext,
		std::vector<FAssetReferenceRouteSegment>& Route,
		const std::string& PropertyPath,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>
	{
		auto Context = InContext;
		Context.bEditorOnly |= Context.InternalInspection && Property && Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
		if (!Property)
			return Error(Durin::AssetLoadErrors::TypeMismatch, "SoftReferenceSchemaMismatch: reflected property metadata is missing.");
		switch (Property->GetKind())
		{
		case DurinCodeGen::EPropertyGenFlags::Object:
		{
			auto* ObjectProperty = static_cast<FObjectProperty*>(Property);
			if (!ObjectProperty->IsObjectPtrWrapper())
				return Error(Durin::AssetLoadErrors::UnsupportedProperty, "AssetReferenceSchemaMismatch: raw object pointers are unsupported.");
			uint8 ReferenceKind = 0;
			if (!Reader.Read(ReferenceKind))
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("AssetReferencePayloadTruncated: {} has no reference tag.", PropertyPath));
			if (ReferenceKind == 0) return {};
			std::string PathString;
			FSoftObjectPath TargetPath;
			if (ReferenceKind == 1)
			{
				uint64 ObjectId = 0;
				if (!Reader.Read(ObjectId) || ObjectId == 0)
					return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceInternalObject: invalid object id.");
				if (!Context.InternalInspection) return {};
				const auto& Objects = Context.InternalInspection->Objects;
				const auto Target = std::ranges::find(Objects, ObjectId, &FAssetPackageObjectInspection::Id);
				if (Target == Objects.end())
					return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceInternalObject: missing target.");
				if (!ResolveInternalTarget(Context.SourcePackage, Target->ObjectPath, TargetPath))
					return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceInternalObject: missing target.");
			}
			else if (ReferenceKind != 2 || !Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| !FSoftObjectPath::TryCreate(PathString, TargetPath))
				return Error(Durin::AssetLoadErrors::InvalidPath, "AssetReferenceInvalidPath: invalid external path.");
			return AppendReference(Context, Route, PropertyPath, Context.ObjectKind, ObjectProperty->GetReferencedClass(), std::move(TargetPath));
		}
		case DurinCodeGen::EPropertyGenFlags::SoftObject:
		{
			uint8 ReferenceKind = 0;
			if (!Reader.Read(ReferenceKind))
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferencePayloadTruncated: {} has no reference tag.", PropertyPath));
			if (ReferenceKind == 0) return {};
			if (ReferenceKind != 1)
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferencePayloadTag: {} has unknown tag {}.", PropertyPath, ReferenceKind));
			std::string PathString;
			if (!Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes) || PathString.empty())
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferencePayloadPath: {} is truncated or overlong.", PropertyPath));
			FSoftObjectPath SoftPath;
			std::string PathError;
			if (const auto PathValidation = FSoftObjectPath::TryCreateWithDiagnostic(PathString, SoftPath); !PathValidation)
			{
				PathError = Durin::ToString(PathValidation.error());
				return Error(Durin::AssetLoadErrors::InvalidPath, std::format(
					"SoftReferenceInvalidPath: {} contains '{}': {}",
					PropertyPath, PathString, PathError));
			}
			auto* SoftProperty = static_cast<FSoftObjectProperty*>(Property);
			return AppendReference(Context, Route, PropertyPath, EAssetReferenceKind::SoftObject, SoftProperty->GetExpectedClass(), std::move(SoftPath));
		}
		case DurinCodeGen::EPropertyGenFlags::Array:
		{
			if (ContainerDepth >= MaximumReferenceContainerDepth)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDepthExceeded: Array route exceeds four levels.");
			auto* Array = static_cast<FArrayProperty*>(Property);
			uint64 Count = 0;
			if (!Array->GetInner() || !Reader.Read(Count) || Count > 10000000)
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferenceArrayPayload: {} has an invalid count.", PropertyPath));
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				Route.push_back({
					.Kind = EAssetReferenceRouteKind::ArrayElement,
					.Index = Index});
				auto Result = ExtractReferenceValue(
					Array->GetInner(), Reader, Context, Route,
					std::format("{}[{}]", PropertyPath, Index), ContainerDepth + 1);
				Route.pop_back();
				if (!Result) return Result;
			}
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Map:
		{
			if (ContainerDepth >= MaximumReferenceContainerDepth)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDepthExceeded: Map route exceeds four levels.");
			auto* Map = static_cast<FMapProperty*>(Property);
			uint64 Count = 0;
			if (!Map->GetKeyProp() || !Map->GetValueProp() || !Reader.Read(Count) || Count > 10000000)
				return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferenceMapPayload: {} has an invalid count.", PropertyPath));
			if (ContainsAssetReferenceProperty(Map->GetKeyProp()))
				return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceSchemaMismatch: reference Map keys are unsupported.");
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				FReflectedValueStorage KeyStorage;
				if (const auto Result = KeyStorage.DefaultConstruct(Map->GetKeyProp(), 0); !Result)
					return Error(Durin::AssetLoadErrors::UnsupportedProperty, ToString(Result.error()));
				auto KeyResult = DecodeReferenceByteToolValue(
					Map->GetKeyProp(),
					KeyStorage.GetContainer(),
					0,
					Reader,
					{},
					ObjectPackage::DastFormatVersion);
				if (!KeyResult)
				{
					KeyResult.error().PushContext("operation", std::format("SoftReferenceMapKey[{}]", Index));
					return KeyResult;
				}
				FByteBuffer KeyToken;
				if (const auto Result = BuildCanonicalMapKeyToken(
					Map->GetKeyProp(), KeyStorage.GetContainer(), 0, KeyToken); !Result)
					return Error(Durin::AssetLoadErrors::UnsupportedProperty, ToString(Result.error()));
				if (KeyToken.size() > MaximumReferenceRouteTokenBytes)
					return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexRouteTokenExceeded: Map key token exceeds 1 MiB.");
				std::string ValuePath = PropertyPath;
				AppendMapTokenDisplay(ValuePath, KeyToken);
				if (ValuePath.size() > MaximumReferenceDisplayRouteBytes)
					return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDisplayPathExceeded: display path exceeds 4 KiB.");
				Route.push_back({
					.Kind = EAssetReferenceRouteKind::MapValue,
					.MapKeyToken = std::move(KeyToken)});
				auto Result = ExtractReferenceValue(
					Map->GetValueProp(), Reader, Context, Route, ValuePath, ContainerDepth + 1);
				Route.pop_back();
				if (!Result) return Result;
			}
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Struct:
		{
			auto* StructProperty = static_cast<FStructProperty*>(Property);
			DStruct* Struct = StructProperty->GetStruct();
			std::string StructName;
			uint64 FieldCount = 0;
			if (!Struct || !Reader.ReadString(StructName, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| StructName != Struct->GetQualifiedName().ToString()
				|| !Reader.Read(FieldCount) || FieldCount > 100000)
				return Error(Durin::AssetLoadErrors::TypeMismatch, std::format("SoftReferenceStructPayload: {} has an incompatible header.", PropertyPath));
			for (uint64 Index = 0; Index < FieldCount; ++Index)
			{
				std::string DeclaringStruct;
				std::string FieldName;
				std::string Signature;
				uint8 Kind = 0;
				uint64 PayloadSize = 0;
				FByteView FieldPayload;
				if (!Reader.ReadString(DeclaringStruct, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.ReadString(FieldName, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.Read(Kind)
					|| !Reader.ReadString(Signature, Durin::PackagePrivate::MaximumPackageStringBytes)
					|| !Reader.Read(PayloadSize) || PayloadSize > Reader.Bytes.size()
					|| !Reader.ReadSpan(static_cast<size_t>(PayloadSize), FieldPayload))
					return Error(Durin::PackageReadErrors::CorruptFile, std::format("SoftReferenceStructPayload: {} has a malformed field.", PropertyPath));
				if (DeclaringStruct != StructName) continue;
				FProperty* Field = Struct->FindPropertyBySerializedName(FName(FieldName), EPropertyScope::DeclaredOnly);
				if (!Field || Field->HasAnyPropertyFlags(EPropertyFlags::Transient)
					|| !ContainsAssetReferenceProperty(Field)) continue;
				if (static_cast<uint8>(Field->GetKind()) != Kind
					|| !Durin::PackagePrivate::IsSerializedTypeSignatureCompatible(Field, Signature))
					return Error(Durin::AssetLoadErrors::TypeMismatch, std::format(
						"SoftReferenceSchemaMismatch: {}.{} has an incompatible signature.",
						PropertyPath, FieldName));
				Route.push_back({
					.Kind = EAssetReferenceRouteKind::StructField,
					.DeclaringType = DeclaringStruct,
					.FieldName = FieldName});
				auto Result = ExtractReferencePropertyValues(
					Field, FieldPayload, Context, Route,
					std::format("{}.{}", PropertyPath, FieldName), ContainerDepth);
				Route.pop_back();
				if (!Result) return Result;
			}
			return {};
		}
		default:
			return Error(Durin::AssetLoadErrors::TypeMismatch, std::format(
				"SoftReferenceSchemaMismatch: {} does not contain a supported soft value.", PropertyPath));
		}
	}

	struct FLoadedSoftReferenceCollector
	{
		const FPackagePath& TargetPath;
		std::vector<FSoftObjectPtr*>& Values;
	};

	struct FLoadedSoftContainerVisitContext
	{
		FLoadedSoftReferenceCollector& Collector;
		FProperty* Inner = nullptr;
		uint32 ContainerDepth = 0;
		std::expected<void, Durin::UnifiedError::FError> Result;
	};

	auto CollectLoadedSoftValue(
		FProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		FLoadedSoftReferenceCollector& Collector,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>;

	auto CollectLoadedSoftArrayElement(
		void* RawContext,
		uint64,
		void* Element) -> bool
	{
		auto& Context = *static_cast<FLoadedSoftContainerVisitContext*>(RawContext);
		Context.Result = CollectLoadedSoftValue(
			Context.Inner, Element, 0, Context.Collector,
			Context.ContainerDepth + 1);
		return Context.Result.has_value();
	}

	auto CollectLoadedSoftMapValue(
		void* RawContext,
		const void*,
		void* Value) -> bool
	{
		auto& Context = *static_cast<FLoadedSoftContainerVisitContext*>(RawContext);
		Context.Result = CollectLoadedSoftValue(
			Context.Inner, Value, 0, Context.Collector,
			Context.ContainerDepth + 1);
		return Context.Result.has_value();
	}

	auto CollectLoadedSoftValue(
		FProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		FLoadedSoftReferenceCollector& Collector,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Property || !Container)
			return Error(Durin::AssetLoadErrors::TypeMismatch, "SoftReferenceMoveSchemaMismatch: live property metadata is unavailable.");
		if (ContainerDepth > MaximumReferenceContainerDepth)
			return Error(Durin::PackageReadErrors::CorruptFile, "SoftReferenceMoveDepthExceeded: live value exceeds four container levels.");
		switch (Property->GetKind())
		{
		case DurinCodeGen::EPropertyGenFlags::SoftObject:
		{
			auto* Value = static_cast<FSoftObjectProperty*>(Property)
				->GetSoftObjectPtr(Container, ArrayIndex);
			if (!Value)
				return Error(Durin::AssetLoadErrors::TypeMismatch, "SoftReferenceMoveSchemaMismatch: live soft value accessor is unavailable.");
			if (!Value->IsNull()
				&& Value->ToSoftObjectPath().GetPackagePath() == Collector.TargetPath)
				Collector.Values.push_back(Value);
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Struct:
		{
			auto* StructProperty = static_cast<FStructProperty*>(Property);
			DStruct* Struct = StructProperty->GetStruct();
			if (!Struct || !Struct->HasCompleteAuthoredFields())
				return Error(Durin::AssetLoadErrors::TypeMismatch, "SoftReferenceMoveSchemaMismatch: live struct metadata is incomplete.");
			void* StructValue = Property->GetValuePtr(Container, ArrayIndex);
			std::expected<void, Durin::UnifiedError::FError> Result;
			Struct->ForEachProperty([&](FProperty* Field) {
				if (!Result || !Field || Field->HasAnyPropertyFlags(EPropertyFlags::Transient)
					|| !ContainsSoftObjectProperty(Field)) return;
				for (uint32 FieldIndex = 0; FieldIndex < Field->GetArrayDim(); ++FieldIndex)
				{
					Result = CollectLoadedSoftValue(
						Field, StructValue, FieldIndex, Collector,
						ContainerDepth + (Field->GetArrayDim() > 1 ? 1 : 0));
					if (!Result) return;
				}
			}, EPropertyScope::DeclaredOnly);
			return Result;
		}
		case DurinCodeGen::EPropertyGenFlags::Array:
		{
			auto* Array = static_cast<FArrayProperty*>(Property);
			if (!Array->GetInner()
				|| !Array->HasCapability(EArrayOpsFlags::MutableTraversal))
				return Error(Durin::AssetLoadErrors::UnsupportedProperty, "SoftReferenceMoveArrayUnavailable: mutable traversal is required.");
			FLoadedSoftContainerVisitContext Context{
				Collector, Array->GetInner(), ContainerDepth};
			const EContainerOpResult VisitResult = Array->VisitMutableElements(
				Container, &CollectLoadedSoftArrayElement, &Context, ArrayIndex);
			if (!Context.Result) return Context.Result;
			if (VisitResult != EContainerOpResult::Success)
				return Error(Durin::AssetLoadErrors::UnsupportedProperty, "SoftReferenceMoveArrayFailed: mutable traversal failed.");
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Map:
		{
			auto* Map = static_cast<FMapProperty*>(Property);
			if (!Map->GetValueProp()
				|| !Map->HasCapability(EMapOpsFlags::MutableMappedTraversal))
				return Error(Durin::AssetLoadErrors::UnsupportedProperty, "SoftReferenceMoveMapUnavailable: mutable value traversal is required.");
			FLoadedSoftContainerVisitContext Context{
				Collector, Map->GetValueProp(), ContainerDepth};
			const EContainerOpResult VisitResult = Map->VisitMutableEntries(
				Container, &CollectLoadedSoftMapValue, &Context, ArrayIndex);
			if (!Context.Result) return Context.Result;
			if (VisitResult != EContainerOpResult::Success)
				return Error(Durin::AssetLoadErrors::UnsupportedProperty, "SoftReferenceMoveMapFailed: mutable value traversal failed.");
			return {};
		}
		default:
			return Error(Durin::AssetLoadErrors::TypeMismatch, "SoftReferenceMoveSchemaMismatch: unsupported live soft container.");
		}
	}

	}

	namespace
	{
		using FReferenceResult = std::expected<void, UnifiedError::FError>;
		using namespace AssetPrivate::LinkerSchema;

		struct FLinkerReferenceReader
		{
			const ObjectPackage::FLinkerTables& Linker;
			bool bIncludeInternal;
			std::unordered_set<FPackagePath>* RemovedImports;
			std::vector<FAssetReferenceRouteSegment> Route;

			auto CollectRemovedImports(const ObjectPackage::FSerializedValue& Value) const -> void
			{
				if (Value.Reference.IsImport())
					RemovedImports->insert(Linker.Imports[Value.Reference.GetTableIndex()].ObjectPath.GetPackagePath());
				for (const auto& Field : Value.Properties) CollectRemovedImports(Field.Value);
				for (const auto& Element : Value.Elements) CollectRemovedImports(Element);
			}

			auto VisitTag(DStructBase* Owner, const ObjectPackage::FPropertyTag& Tag,
				FReferenceExtractionContext Context, const std::string& Path, uint32 Depth) -> FReferenceResult
			{
				const auto Binding = ResolvePropertyForLoad(Owner, Tag.FieldName, TypeKind(Tag.Type), TypeSignature(Tag.Type));
				if (Binding.Route == EPropertyLoadRoute::Removed)
				{
					if (RemovedImports) CollectRemovedImports(Tag.Value);
					return {};
				}
				auto* Property = Binding.Property;
				if (!Property)
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: {}::{} has incompatible metadata.", Tag.DeclaringType, Path));
				if (Property->HasAnyPropertyFlags(EPropertyFlags::Transient)) return {};
				if (!ContainsAssetReferenceProperty(Property))
				{
					// A struct may have lost its last reference in the current schema.
					if (!RemovedImports) return {};
					using K = ObjectPackage::EValueKind;
					auto Leaf = Tag.Type;
					while (Leaf.GetKind() == K::Array || Leaf.GetKind() == K::FixedArray || Leaf.GetKind() == K::Map)
						Leaf = Leaf.GetParameter(Leaf.GetKind() == K::Map ? 1 : 0);
					if (Leaf.GetKind() != K::Struct) return {};
				}
				const auto Dim = Tag.Type.GetKind() == ObjectPackage::EValueKind::FixedArray ? Tag.Value.Elements.size() : 1;
				if (Property->GetArrayDim() != Dim)
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: {} has incompatible array dimensions.", Path));
				return Visit(Property, Tag.Type, Tag.Value, Context, Path, Depth);
			}

			auto Visit(FProperty* Property, ObjectPackage::FPropertyTypeName Type, const ObjectPackage::FSerializedValue& Value,
				FReferenceExtractionContext Context, const std::string& Path, uint32 Depth) -> FReferenceResult
			{
				using K = ObjectPackage::EValueKind;
				if (Path.size() > MaximumReferenceDisplayRouteBytes || Depth > MaximumReferenceContainerDepth)
					return Error(PackageReadErrors::CorruptFile, "AssetReferenceIndexRouteExceeded: reference route exceeds limits.");
				Context.bEditorOnly |= bIncludeInternal && Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
				switch (Type.GetKind())
				{
				case K::HardReference:
				{
					if (Value.Reference.IsNull()) return {};
					auto* Object = static_cast<FObjectProperty*>(Property);
					if (!Object->IsObjectPtrWrapper())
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
					return AppendReference(Context, Route, Path, Context.ObjectKind, Object->GetReferencedClass(), std::move(Target));
				}
				case K::SoftReference:
				{
					if (Value.Text.empty()) return {};
					FSoftObjectPath Target;
					if (!FSoftObjectPath::TryCreate(Value.Text, Target))
						return Error(AssetLoadErrors::InvalidPath, std::format("SoftReferenceInvalidPath: {} has an invalid path.", Path));
					return AppendReference(Context, Route, Path, EAssetReferenceKind::SoftObject,
						static_cast<FSoftObjectProperty*>(Property)->GetExpectedClass(), std::move(Target));
				}
				case K::Struct:
				{
					auto* Struct = static_cast<FStructProperty*>(Property)->GetStruct();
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
					auto* Inner = Fixed ? Property : static_cast<FArrayProperty*>(Property)->GetInner();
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
					if (ContainsAssetReferenceProperty(Map->GetKeyProp()))
						return Error(AssetLoadErrors::TypeMismatch, "AssetReferenceSchemaMismatch: reference Map keys are unsupported.");
					for (size_t Index = 0; Index < Value.Elements.size(); Index += 2)
					{
						FByteBuffer Token;
						if (!ObjectPackage::BuildCanonicalMapKeyToken(Type.GetParameter(0), Value.Elements[Index], Token)
							|| Token.size() > MaximumReferenceRouteTokenBytes)
							return Error(PackageReadErrors::CorruptFile, "AssetReferenceIndexRouteToken: invalid Map key token.");
						std::string Child = Path;
						AppendMapTokenDisplay(Child, Token);
						Route.push_back({.Kind = EAssetReferenceRouteKind::MapValue, .MapKeyToken = std::move(Token)});
						auto Result = Visit(Map->GetValueProp(), Type.GetParameter(1), Value.Elements[Index + 1], Context, Child, Depth + 1);
						Route.pop_back();
						if (!Result) return Result;
					}
					return {};
				}
				default:
					return Error(AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: unsupported reference type at {}.", Path));
				}
			}
		};
	}

	auto AssetPrivate::TaggedPackage::ExtractReferences(const ObjectPackage::FLinkerTables& Linker,
		const FAssetPackageFingerprint& Fingerprint, std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal,
		std::unordered_set<FPackagePath>* OutRemovedImports)
		-> std::expected<void, UnifiedError::FError>
	{
		if (OutRemovedImports) OutRemovedImports->clear();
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
		std::unordered_set<FPackagePath> RemovedImports;
		FLinkerReferenceReader Reader{Linker, bIncludeInternal, OutRemovedImports ? &RemovedImports : nullptr};
		for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
		{
			const auto& Export = Linker.Exports[Index];
			auto* Class = FindClassByQualifiedName(FName(Export.ClassName));
			if (!Class)
				return Error(AssetLoadErrors::UnknownClass, std::format("AssetReferenceIndexUnknownClass: {} is unavailable.", Export.ClassName));
			for (const auto& Tag : Export.Properties)
			{
				auto* Owner = FindClassByQualifiedName(FName(Tag.DeclaringType));
				if (!Owner || !Class->IsChildOf(Owner))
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
		if (OutRemovedImports) *OutRemovedImports = std::move(RemovedImports);
		OutReferences = std::move(References);
		return {};
	}

	auto CollectLoadedAssetPackageSoftReferences(
		DPackage* Package,
		const FPackagePath& TargetPath,
		std::vector<FSoftObjectPtr*>& OutValues) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Package || Package->GetTopLevelAssets().empty())
			return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "SoftReferenceMoveInvalidPackage: loaded package has no top-level assets.");
		std::vector<DObject*> Objects;
		for (DObject* Asset : Package->GetTopLevelAssets())
			GatherObjects(Asset, Objects);
		FLoadedSoftReferenceCollector Collector{TargetPath, OutValues};
		std::expected<void, Durin::UnifiedError::FError> Result;
		for (DObject* Object : Objects)
		{
			Object->GetClass()->ForEachProperty([&](FProperty* Property) {
				if (!Result || !Property
					|| Property->HasAnyPropertyFlags(EPropertyFlags::Transient)
					|| !ContainsSoftObjectProperty(Property)) return;
				for (uint32 ArrayIndex = 0;
					ArrayIndex < Property->GetArrayDim(); ++ArrayIndex)
				{
					Result = CollectLoadedSoftValue(
						Property, Object, ArrayIndex, Collector,
						Property->GetArrayDim() > 1 ? 1 : 0);
					if (!Result) return;
				}
			}, EPropertyScope::IncludeInherited);
			if (!Result) return Result;
		}
		return {};
	}

	auto AssetReferenceLess(const FAssetReferenceEdge& Left, const FAssetReferenceEdge& Right) -> bool
	{
		return AssetReferenceLessImpl(Left, Right);
	}

	namespace
	{
		auto ExtractAssetReferencesInternal(
			const FPackagePath& SourcePackage,
			const FAssetPackageInspection& Inspection,
			std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal) -> std::expected<void, Durin::UnifiedError::FError>
		{
			OutReferences.clear();
			if (!SourcePackage.IsValid())
				return Error(Durin::AssetLoadErrors::InvalidPath, "AssetReferenceIndexInvalidSource: source package path is invalid.");
			if (Inspection.Objects.empty())
				return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceIndexInvalidPackage: package has no main object.");
			for (const auto& Asset : Inspection.Header.TopLevelAssets)
			{
				const auto Object = std::ranges::find_if(Inspection.Objects,
					[&](const FAssetPackageObjectInspection& Candidate) {
						return Candidate.OuterId == 0
							&& Candidate.ObjectName == Asset.AssetPath.GetAssetName();
					});
				if (Object == Inspection.Objects.end() || Object->ClassName != Asset.AssetClassName)
					return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceIndexRuntimeTypeMismatch: exact asset and export classes differ.");
			}

			std::vector<FAssetReferenceEdge> References;
			for (const FAssetPackageObjectInspection& Object : Inspection.Objects)
			{
				DClass* ObjectClass = FindClassByQualifiedName(FName(Object.ClassName));
				if (!ObjectClass)
					return Error(Durin::AssetLoadErrors::UnknownClass, std::format(
						"AssetReferenceIndexUnknownClass: {} is unavailable.", Object.ClassName));
				for (const FAssetPackageField& Field : Object.Fields)
				{
					DClass* DeclaringClass = FindClassByQualifiedName(FName(Field.DeclaringClass));
					FProperty* Property = DeclaringClass && ObjectClass->IsChildOf(DeclaringClass)
						? DeclaringClass->FindPropertyBySerializedName(FName(Field.Name), EPropertyScope::DeclaredOnly)
						: nullptr;
					if (!Property)
					{
						if (Field.TypeSignature.find("SoftObject:") != std::string::npos
							|| Field.TypeSignature.find("Object:") != std::string::npos)
							return Error(Durin::AssetLoadErrors::TypeMismatch, std::format(
								"AssetReferenceSchemaMismatch: {}::{} has no current property metadata.",
								Field.DeclaringClass, Field.Name));
						continue;
					}
					const bool bCurrentContainsReference = ContainsAssetReferenceProperty(Property);
					const bool bStoredContainsReference =
						Field.TypeSignature.find("SoftObject:") != std::string::npos
						|| Field.TypeSignature.find("Object:") != std::string::npos;
					if (Property->GetKind() != Field.Kind
						|| !Durin::PackagePrivate::IsSerializedTypeSignatureCompatible(Property, Field.TypeSignature))
					{
						if (bCurrentContainsReference || bStoredContainsReference)
							return Error(Durin::AssetLoadErrors::TypeMismatch, std::format(
								"AssetReferenceSchemaMismatch: {}::{} has incompatible kind or signature.",
								Field.DeclaringClass, Field.Name));
						continue;
					}
					if (!bCurrentContainsReference) continue;
					FReferenceExtractionContext Context{
						.SourcePackage = SourcePackage,
						.Fingerprint = Inspection.Fingerprint,
						.ObjectId = Object.Id,
						.ClassName = Object.ClassName,
						.DeclaringType = Field.DeclaringClass,
						.FieldName = Field.Name,
						.ObjectKind = Object.ClassName == "Durin::DAssetRedirector"
							? EAssetReferenceKind::Redirect
							: EAssetReferenceKind::HardObject,
						.References = References, .InternalInspection = bIncludeInternal ? &Inspection : nullptr};
					std::vector<FAssetReferenceRouteSegment> Route;
					auto Result = ExtractReferencePropertyValues(
						Property, Field.Payload, Context, Route, Field.Name, 0);
					if (!Result) return Result;
				}
			}
			std::ranges::sort(References, &AssetReferenceLess);
			OutReferences = std::move(References);
			return {};
		}
	}

	auto ExtractAssetReferences(
		const FPackagePath& SourcePackage,
		const FAssetPackageInspection& Inspection,
		std::vector<FAssetReferenceEdge>& OutReferences, bool bIncludeInternal) -> std::expected<void, Durin::UnifiedError::FError>
	{
		return ExtractAssetReferencesInternal(
			SourcePackage, Inspection, OutReferences, bIncludeInternal);
	}
}
