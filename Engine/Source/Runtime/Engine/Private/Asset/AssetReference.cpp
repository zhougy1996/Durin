#include "AssetMutationReferenceInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageCodec.h"
#include "AssetPackageArchive.h"
#include "DObject/PackageValueCodec.h"
#include "Asset/PackageVersionPolicy.h"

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

		struct FPackageFile
		{
			uint32 FormatVersion = 0;
			std::vector<FAssetData> TopLevelAssets;
			std::vector<FPackagePath> Dependencies;
			std::vector<FPackagePath> SoftDependencies;
			std::vector<FPackagePath> BuildDependencies;
		};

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
		const FAssetPackageObjectInspection& Object;
		std::string_view DeclaringType;
		std::string_view FieldName;
		EAssetReferenceKind ObjectKind = EAssetReferenceKind::HardObject;
		std::vector<FAssetReferenceEdge>& References;
		const FAssetPackageInspection* InternalInspection = nullptr;
		bool bEditorOnly = false;
	};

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
		Context.bEditorOnly |= Property && Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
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
				std::string Relative = Target->ObjectPath;
				const auto Separator = Relative.find('/');
				std::ranges::replace(Relative, '/', '.');
				if (Separator != std::string::npos) Relative[Separator] = ':';
				if (!FSoftObjectPath::TryCreate(Context.SourcePackage.ToString() + "." + Relative, TargetPath))
					return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceInternalObject: missing target.");
			}
			else if (ReferenceKind != 2 || !Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| !FSoftObjectPath::TryCreate(PathString, TargetPath))
				return Error(Durin::AssetLoadErrors::InvalidPath, "AssetReferenceInvalidPath: invalid external path.");
			DClass* ExpectedClass = ObjectProperty->GetReferencedClass();
			if (!ExpectedClass)
				return Error(Durin::AssetLoadErrors::TypeMismatch, std::format("AssetReferenceSchemaMismatch: {} has no referenced class.", PropertyPath));
			if (PropertyPath.size() > MaximumReferenceDisplayRouteBytes)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDisplayRouteExceeded: display route exceeds 4 KiB.");
			if (Context.References.size() >= MaximumReferencesPerPackage)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexOccurrenceExceeded: package exceeds 100,000 occurrences.");
			Context.References.push_back({
				.SourcePackage = Context.SourcePackage,
				.SourceFingerprint = Context.Fingerprint,
				.SourceObjectId = Context.Object.Id,
				.SourceClass = Context.Object.ClassName,
				.DeclaringType = std::string(Context.DeclaringType),
				.FieldName = std::string(Context.FieldName),
				.Kind = Context.ObjectKind,
				.ExpectedClass = ExpectedClass->GetQualifiedName().ToString(),
				.TargetPath = std::move(TargetPath),
				.Route = Route,
				.DisplayRoute = PropertyPath, .bEditorOnly = Context.InternalInspection && Context.bEditorOnly});
			return {};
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
			DClass* ExpectedClass = SoftProperty->GetExpectedClass();
			if (!ExpectedClass)
				return Error(Durin::AssetLoadErrors::TypeMismatch, std::format("SoftReferenceSchemaMismatch: {} has no expected class.", PropertyPath));
			if (PropertyPath.size() > MaximumReferenceDisplayRouteBytes)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexDisplayRouteExceeded: display route exceeds 4 KiB.");
			if (Context.References.size() >= MaximumReferencesPerPackage)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceIndexOccurrenceExceeded: package exceeds 100,000 occurrences.");
			Context.References.push_back({
				.SourcePackage = Context.SourcePackage,
				.SourceFingerprint = Context.Fingerprint,
				.SourceObjectId = Context.Object.Id,
				.SourceClass = Context.Object.ClassName,
				.DeclaringType = std::string(Context.DeclaringType),
				.FieldName = std::string(Context.FieldName),
				.Kind = EAssetReferenceKind::SoftObject,
				.ExpectedClass = ExpectedClass->GetQualifiedName().ToString(),
				.TargetPath = SoftPath,
				.Route = Route,
				.DisplayRoute = PropertyPath, .bEditorOnly = Context.InternalInspection && Context.bEditorOnly});
			return {};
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
					ObjectPackage::DastV12FormatVersion);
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

	auto CollectLoadedPackageSoftReferences(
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

	auto FindFixupDestination(
		const FPackagePath& Source,
		std::span<const FAssetPackageReferenceMapping> Mappings) -> const FPackagePath*
	{
		const auto It = std::ranges::find(Mappings, Source,
			&FAssetPackageReferenceMapping::SourcePath);
		return It == Mappings.end() ? nullptr : &It->DestinationPath;
	}

	auto RewriteSerializedReferenceValue(
		FProperty* Property,
		Durin::PackagePrivate::FByteReader& Reader,
		Durin::PackagePrivate::FByteWriter& Writer,
		std::span<const FAssetPackageReferenceMapping> Mappings,
		uint64& RewriteCount,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>;

	auto RewriteSerializedReferenceProperty(
		FProperty* Property,
		FByteView Payload,
		std::span<const FAssetPackageReferenceMapping> Mappings,
		FByteBuffer& OutPayload,
		uint64& RewriteCount,
		uint32 ContainerDepth = 0) -> std::expected<void, Durin::UnifiedError::FError>
	{
		Durin::PackagePrivate::FByteReader Reader{Payload};
		Durin::PackagePrivate::FByteWriter Writer;
		for (uint32 ArrayIndex = 0; ArrayIndex < Property->GetArrayDim(); ++ArrayIndex)
		{
			auto Result = RewriteSerializedReferenceValue(
				Property, Reader, Writer, Mappings, RewriteCount,
				ContainerDepth + (Property->GetArrayDim() > 1 ? 1 : 0));
			if (!Result) return Result;
		}
		if (Reader.Offset != Payload.size())
			return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupTrailingBytes: field payload has trailing bytes.");
		OutPayload = std::move(Writer.Bytes);
		return {};
	}

	auto RewriteSerializedReferenceValue(
		FProperty* Property,
		Durin::PackagePrivate::FByteReader& Reader,
		Durin::PackagePrivate::FByteWriter& Writer,
		std::span<const FAssetPackageReferenceMapping> Mappings,
		uint64& RewriteCount,
		uint32 ContainerDepth) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!Property || ContainerDepth > MaximumReferenceContainerDepth)
			return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceFixupSchemaMismatch: serialized container metadata is invalid.");
		switch (Property->GetKind())
		{
		case DurinCodeGen::EPropertyGenFlags::Object:
		{
			uint8 Kind = 0;
			if (!Reader.Read(Kind))
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupTruncated: missing object reference tag.");
			Writer.Write(Kind);
			if (Kind == 0) return {};
			if (Kind == 1)
			{
				uint64 ObjectId = 0;
				if (!Reader.Read(ObjectId) || ObjectId == 0)
					return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "AssetReferenceFixupInternalObject: invalid object id.");
				Writer.Write(ObjectId);
				return {};
			}
			if (Kind != 2)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupTag: unknown object reference tag.");
			std::string PathString;
			FPackagePath Path;
			if (!Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| !FPackagePath::TryCreate(PathString, Path))
				return Error(Durin::AssetLoadErrors::InvalidPath, "AssetReferenceFixupPath: invalid external object path.");
			if (const FPackagePath* Destination = FindFixupDestination(Path, Mappings))
			{
				Writer.WriteString(Destination->GetView());
				++RewriteCount;
			}
			else Writer.WriteString(PathString);
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::SoftObject:
		{
			uint8 Kind = 0;
			if (!Reader.Read(Kind))
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupTruncated: missing soft reference tag.");
			Writer.Write(Kind);
			if (Kind == 0) return {};
			if (Kind != 1)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupTag: unknown soft reference tag.");
			std::string PathString;
			FSoftObjectPath Path;
			std::string PathError;
			if (!Reader.ReadString(PathString, Durin::PackagePrivate::MaximumPackageStringBytes)
				|| PathString.empty())
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupPath: soft path is truncated or overlong.");
			if (const auto PathValidation = FSoftObjectPath::TryCreateWithDiagnostic(PathString, Path); !PathValidation)
			{
				PathError = Durin::ToString(PathValidation.error());
				return Error(AssetLoadErrors::InvalidPath, std::move(PathError));
			}
			if (const FPackagePath* Destination = FindFixupDestination(
				Path.GetPackagePath(), Mappings))
			{
				Writer.WriteString(Destination->GetView());
				++RewriteCount;
			}
			else Writer.WriteString(PathString);
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Array:
		{
			auto* Array = static_cast<FArrayProperty*>(Property);
			uint64 Count = 0;
			if (!Array->GetInner() || !Reader.Read(Count) || Count > 10000000)
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupArrayPayload: invalid count.");
			Writer.Write(Count);
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				auto Result = RewriteSerializedReferenceValue(
					Array->GetInner(), Reader, Writer, Mappings,
					RewriteCount, ContainerDepth + 1);
				if (!Result) return Result;
			}
			return {};
		}
		case DurinCodeGen::EPropertyGenFlags::Map:
		{
			auto* Map = static_cast<FMapProperty*>(Property);
			uint64 Count = 0;
			if (!Map->GetKeyProp() || !Map->GetValueProp()
				|| !Reader.Read(Count) || Count > 10000000
				|| ContainsAssetReferenceProperty(Map->GetKeyProp()))
				return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupMapPayload: invalid map schema or count.");
			Writer.Write(Count);
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				const size_t KeyOffset = Reader.Offset;
				FReflectedValueStorage KeyStorage;
				if (const auto Result = KeyStorage.DefaultConstruct(Map->GetKeyProp(), 0); !Result)
					return Error(Durin::AssetLoadErrors::UnsupportedProperty, ToString(Result.error()));
				auto Result = DecodeReferenceByteToolValue(
					Map->GetKeyProp(),
					KeyStorage.GetContainer(),
					0,
					Reader,
					{},
					ObjectPackage::DastV12FormatVersion);
				if (!Result) return Result;
				Writer.WriteBytes(Reader.Bytes.subspan(KeyOffset, Reader.Offset - KeyOffset));
				Result = RewriteSerializedReferenceValue(
					Map->GetValueProp(), Reader, Writer, Mappings,
					RewriteCount, ContainerDepth + 1);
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
				return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceFixupStructPayload: incompatible header.");
			Writer.WriteString(StructName);
			Writer.Write(FieldCount);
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
					return Error(Durin::PackageReadErrors::CorruptFile, "AssetReferenceFixupStructPayload: malformed field.");
				Writer.WriteString(DeclaringStruct);
				Writer.WriteString(FieldName);
				Writer.Write(Kind);
				Writer.WriteString(Signature);
				FProperty* Field = DeclaringStruct == StructName
					? Struct->FindPropertyBySerializedName(FName(FieldName), EPropertyScope::DeclaredOnly) : nullptr;
				if (!Field || Field->HasAnyPropertyFlags(EPropertyFlags::Transient)
					|| !ContainsAssetReferenceProperty(Field))
				{
					Writer.Write(PayloadSize);
					Writer.WriteBytes(FieldPayload.data(), FieldPayload.size());
					continue;
				}
				if (static_cast<uint8>(Field->GetKind()) != Kind
					|| !Durin::PackagePrivate::IsSerializedTypeSignatureCompatible(Field, Signature))
					return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceFixupSchemaMismatch: struct field signature changed.");
				FByteBuffer RewrittenPayload;
				auto Result = RewriteSerializedReferenceProperty(
					Field, FieldPayload, Mappings, RewrittenPayload,
					RewriteCount, ContainerDepth);
				if (!Result) return Result;
				Writer.Write(uint64(RewrittenPayload.size()));
				Writer.WriteBytes(RewrittenPayload.data(), RewrittenPayload.size());
			}
			return {};
		}
		default:
			return Error(Durin::AssetLoadErrors::TypeMismatch, "AssetReferenceFixupSchemaMismatch: unsupported serialized reference container.");
		}
	}

	auto RewritePackageReferences(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& PackagePath,
		std::span<const FAssetPackageReferenceMapping> Mappings,
		uint64 ExpectedRewriteCount,
		FByteBuffer& OutBytes) -> std::expected<void, UnifiedError::FError>
	{
		const AssetPrivate::FAssetPackageCodec* Codec = nullptr;
		if (auto Result = AssetPrivate::ResolveAssetPackageReader(Bytes, Codec); !Result)
			return Result;
		if (!Codec->bCanMutate)
			return Error(PackageReadErrors::UnsupportedVersion,
				"Reference rewrite requires package mutation capability.");
		AssetPrivate::FAssetPackageEncodedClosure Closure;
		auto Result = Codec->RewriteReferences(
			{.PackageBytes = Bytes, .BulkBytes = BulkBytes,
				.PackagePath = PackagePath, .PhysicalPackageBytes = Bytes.size()},
			Mappings, ExpectedRewriteCount, Closure);
		if (!Result) return std::unexpected(ObjectPackage::ToError(Result));
		if (!std::ranges::equal(Closure.BulkBytes, BulkBytes))
			return Error(PackageReadErrors::CorruptFile,
				"Reference rewrite unexpectedly changed the package bulk closure.");
		OutBytes = std::move(Closure.PackageBytes);
		return {};
	}

	auto ReadPackageMetadata(
		FByteView Bytes,
		FByteView BulkBytes,
		const FPackagePath& PackagePath,
		FPackageFile& OutFile) -> std::expected<void, Durin::UnifiedError::FError>
	{
		const AssetPrivate::FAssetPackageCodec* Codec = nullptr;
		if (auto Result = AssetPrivate::ResolveAssetPackageReader(Bytes, Codec); !Result)
			return Result;
		FAssetPackageHeader Header;
		if (auto Result = Codec->ReadHeader(
			{.PackageBytes = Bytes, .BulkBytes = BulkBytes,
				.PackagePath = PackagePath, .PhysicalPackageBytes = Bytes.size()}, Header); !Result)
			return Result;
		FPackageFile File{
			.FormatVersion = Header.FormatVersion,
			.TopLevelAssets = Header.TopLevelAssets};
		File.Dependencies = std::move(Header.Dependencies);
		File.SoftDependencies = std::move(Header.SoftDependencies);
		File.BuildDependencies = std::move(Header.BuildDependencies);
		OutFile = std::move(File);
		return {};
	}

	}

	namespace AssetPrivate
	{
		auto RewritePackageReferencesForMutation(
			FByteView Bytes,
			FByteView BulkBytes,
			const FPackagePath& PackagePath,
			std::span<const FAssetPackageReferenceMapping> Mappings,
			uint64 ExpectedRewriteCount,
			FByteBuffer& OutBytes) -> std::expected<void, UnifiedError::FError>
		{
			return RewritePackageReferences(
				Bytes, BulkBytes, PackagePath, Mappings,
				ExpectedRewriteCount, OutBytes);
		}

		auto ReadMutationPackageMetadata(
			FByteView Bytes,
			FByteView BulkBytes,
			const FPackagePath& PackagePath,
			FMutationPackageMetadata& OutMetadata) -> std::expected<void, Durin::UnifiedError::FError>
		{
			FPackageFile File;
			auto Result = ReadPackageMetadata(
				Bytes, BulkBytes, PackagePath, File);
			if (!Result) return Result;
			OutMetadata = {
				.FormatVersion = File.FormatVersion,
				.TopLevelAssets = std::move(File.TopLevelAssets),
				.Dependencies = std::move(File.Dependencies),
				.SoftDependencies = std::move(File.SoftDependencies),
				.BuildDependencies = std::move(File.BuildDependencies)};
			return {};
		}

		auto CollectLoadedPackageSoftReferencesForMutation(
			DPackage* Package,
			const FPackagePath& TargetPath,
			std::vector<FSoftObjectPtr*>& OutValues) -> std::expected<void, Durin::UnifiedError::FError>
		{
			return CollectLoadedPackageSoftReferences(
				Package, TargetPath, OutValues);
		}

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
						.Object = Object,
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
