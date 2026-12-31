#include "DObject/DurinPropertyTypes.h"

#include "DObject/Class.h"
#include "PropertyIdentityPrivate.h"
#include "PropertyStorage.h"
#include "NumericArray.h"
#include "DObject/CanonicalMapKey.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/PropertyKindTraits.h"

namespace Durin
{
	auto ArePropertyTypesSame(const FProperty* A, const FProperty* B) -> bool
	{
		return A && A->SameType(B, EPropertyTypeMatch::Native);
	}

	auto FProperty::SameType(const FProperty* Other, EPropertyTypeMatch Match) const -> bool
	{
		if (!Other || GetClass() != Other->GetClass() || GetArrayDim() != Other->GetArrayDim()) return false;
		if (Match == EPropertyTypeMatch::Snapshot && this == Other) return true;
		if ((Match == EPropertyTypeMatch::Snapshot || GetArrayDim() > 1) && GetElementSize() != Other->GetElementSize()) return false;
		if (Match == EPropertyTypeMatch::Native && (GetValueSize() != Other->GetValueSize()
			|| GetValueAlignment() != Other->GetValueAlignment())) return false;
		return SameTypeDetails(*Other, Match);
	}

	auto FObjectPropertyBase::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		const auto* Type = static_cast<const FObjectPropertyBase&>(Other).GetReferencedClass();
		if (Match == EPropertyTypeMatch::Native) return ReferencedClass == Type;
		auto Name = [](const DClass* Class) { return Class ? Class->GetQualifiedName() : FName(); };
		return Name(ReferencedClass) == Name(Type);
	}

	auto FObjectProperty::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		return FObjectPropertyBase::SameTypeDetails(Other, Match)
			&& (Match == EPropertyTypeMatch::Snapshot || bIsObjectPtrWrapper == static_cast<const FObjectProperty&>(Other).IsObjectPtrWrapper());
	}

	auto FEnumProperty::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		const auto* Type = static_cast<const FEnumProperty&>(Other).GetEnum();
		if (Match == EPropertyTypeMatch::Native) return GetEnum() == Type;
		return GetEnum() && Type && GetEnum()->GetQualifiedName() == Type->GetQualifiedName();
	}

	auto FStructProperty::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		const auto* Type = static_cast<const FStructProperty&>(Other).GetStruct();
		if (Match == EPropertyTypeMatch::Native) return GetStruct() == Type;
		return GetStruct() && Type && GetStruct()->GetQualifiedName() == Type->GetQualifiedName();
	}

	auto FArrayProperty::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		return Inner && Inner->SameType(static_cast<const FArrayProperty&>(Other).GetInner(), Match);
	}

	auto FMapProperty::SameTypeDetails(const FProperty& Other, EPropertyTypeMatch Match) const -> bool
	{
		const auto& Map = static_cast<const FMapProperty&>(Other);
		return KeyProp && ValueProp && KeyProp->SameType(Map.GetKeyProp(), Match) && ValueProp->SameType(Map.GetValueProp(), Match);
	}

	auto FProperty::GetDeprecatedName() const -> std::optional<FName>
	{
		if (!IsDeprecated()) return std::nullopt;
		constexpr std::string_view Suffix = "_DEPRECATED";
		const auto Name = NamePrivate.GetPlainNameView();
		if (NamePrivate.HasNumber() || Name.size() <= Suffix.size() || !Name.ends_with(Suffix)) return std::nullopt;
		return FName(Name.substr(0, Name.size() - Suffix.size()));
	}

	auto FProperty::ApplyMetadata(const FPropertyMetadataParams& Params) -> void
	{
		CheckMutable();
		if (Params.DisplayName && *Params.DisplayName) SetMetaData("DisplayName", Params.DisplayName);
		if (Params.ToolTip && *Params.ToolTip) SetMetaData("ToolTip", Params.ToolTip);
		if (Params.Category && *Params.Category) SetMetaData("Category", Params.Category);
		if (Params.HasNumericMetadata())
		{
			NumericMetadata = std::make_unique<const FPropertyNumericMetadata>(FPropertyNumericMetadata{
				.Units = Params.Units, .Step = Params.Step, .Precision = Params.Precision,
				.ClampMin = Params.ClampMin, .ClampMax = Params.ClampMax,
				.UIMin = Params.UIMin, .UIMax = Params.UIMax});
		}
	}

	namespace
	{
		template<typename T>
		auto MetadataNumberAs(const FPropertyMetadataNumber& Number) -> T
		{
			if constexpr (std::is_signed_v<T> && std::is_integral_v<T>) return static_cast<T>(Number.Signed);
			if constexpr (std::is_unsigned_v<T>) return static_cast<T>(Number.Unsigned);
			if constexpr (std::is_same_v<T, float>) return Number.Float;
			return static_cast<T>(Number.Double);
		}

		template<typename T>
		auto ValidateScalarMetadata(const FPropertyNumericMetadata& Metadata, const void* Value) -> std::expected<void, FPropertyEditValueError>
		{
			const T Current = *static_cast<const T*>(Value);
			FPropertyEditValueError Error{.Minimum = Metadata.ClampMin, .Maximum = Metadata.ClampMax};
			if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) Error.Current = FPropertyMetadataNumber::FromSigned(Current);
			else if constexpr (std::is_integral_v<T>) Error.Current = FPropertyMetadataNumber::FromUnsigned(Current);
			else if constexpr (std::is_same_v<T, float>) Error.Current = FPropertyMetadataNumber::FromFloat(Current);
			else Error.Current = FPropertyMetadataNumber::FromDouble(Current);
			if constexpr (std::is_floating_point_v<T>)
			{
				if ((Metadata.ClampMin.Kind != EPropertyMetadataNumericKind::None
					|| Metadata.ClampMax.Kind != EPropertyMetadataNumericKind::None) && !std::isfinite(Current))
					Error.Code = EPropertyEditValueError::NonFinite;
			}
			if (Error.Code == EPropertyEditValueError::None && Metadata.ClampMin.Kind != EPropertyMetadataNumericKind::None
				&& Current < MetadataNumberAs<T>(Metadata.ClampMin)) Error.Code = EPropertyEditValueError::BelowMinimum;
			if (Error.Code == EPropertyEditValueError::None && Metadata.ClampMax.Kind != EPropertyMetadataNumericKind::None
				&& Current > MetadataNumberAs<T>(Metadata.ClampMax)) Error.Code = EPropertyEditValueError::AboveMaximum;
			if (Error.Code == EPropertyEditValueError::None) return {};
			return std::unexpected(std::move(Error));
		}

		auto ValidateMetadataValue(const FProperty* Property, const FPropertyNumericMetadata& Metadata,
			const void* Value) -> std::expected<void, FPropertyEditValueError>
		{
			auto Result = Property->ValidateBounds(Metadata, Value);
			if (!Result)
			{
				if (Result.error().PropertyName.empty()) Result.error().PropertyName = Property->NamePrivate.ToString();
				Result.error().Route.insert(Result.error().Route.begin(), Property->NamePrivate.ToString());
			}
			return Result;
		}
	}

	template<typename T>
	static auto ValidatePlainBounds(const FPropertyNumericMetadata& Metadata, const void* Value)
		-> std::expected<void, FPropertyEditValueError>
	{
		if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
			return ValidateScalarMetadata<T>(Metadata, Value);
		else return {};
	}

#define DURIN_VALIDATE_BOUNDS(Tag, Native, Base) \
	auto F##Tag##Property::ValidateBounds(const FPropertyNumericMetadata& Metadata, const void* Value) const \
		-> std::expected<void, FPropertyEditValueError> \
	{ \
		return ValidatePlainBounds<Native>(Metadata, Value); \
	}
	DURIN_FOR_EACH_PLAIN_PROPERTY(DURIN_VALIDATE_BOUNDS)
	DURIN_VALIDATE_BOUNDS(Blob, FByteBuffer, FProperty)
#undef DURIN_VALIDATE_BOUNDS

	auto FStructProperty::ValidateBounds(const FPropertyNumericMetadata& Metadata, const void* Value) const
		-> std::expected<void, FPropertyEditValueError>
	{
		if (!Struct) return std::unexpected(FPropertyEditValueError{.Code = EPropertyEditValueError::MissingStruct});
		std::expected<void, FPropertyEditValueError> Nested;
		Struct->ForEachProperty([&](FProperty* Field) {
			if (Nested && Field) Nested = ValidateMetadataValue(Field, Metadata, Field->GetValuePtr(Value));
		}, EPropertyScope::DeclaredOnly);
		return Nested;
	}

	auto ToString(const FPropertyEditValueError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case EPropertyEditValueError::None: return {};
		case EPropertyEditValueError::NonFinite: return "The proposed value is non-finite and violates its property-edit bounds.";
		case EPropertyEditValueError::BelowMinimum: return "The proposed value is below ClampMin.";
		case EPropertyEditValueError::AboveMaximum: return "The proposed value exceeds ClampMax.";
		case EPropertyEditValueError::MissingStruct: return "The reflected Struct metadata is unavailable.";
		default: return "The reflected property value is unavailable.";
		}
	}

	auto ValidatePropertyEditValue(const FProperty* Property, const void* Container,
		uint32 ArrayIndex) -> std::expected<void, FPropertyEditValueError>
	{
		std::expected<void, FPropertyEditValueError> Result;
		if (!Property) Result = std::unexpected(FPropertyEditValueError{.Code = EPropertyEditValueError::NullProperty});
		else if (!Container) Result = std::unexpected(FPropertyEditValueError{.Code = EPropertyEditValueError::NullContainer});
		else if (ArrayIndex >= Property->GetArrayDim()) Result = std::unexpected(FPropertyEditValueError{.Code = EPropertyEditValueError::InvalidArrayIndex});
		else
		{
			const auto* Metadata = Property->GetNumericMetadata();
			if (!Metadata || !Metadata->HasBounds()) return {};
			Result = ValidateMetadataValue(Property, *Metadata, Property->GetValuePtr(Container, ArrayIndex));
		}
		if (!Result)
		{
			Result.error().ArrayIndex = ArrayIndex;
			if (Property)
			{
				Result.error().ArrayDim = Property->GetArrayDim();
				if (Result.error().PropertyName.empty()) Result.error().PropertyName = Property->NamePrivate.ToString();
			}
		}
		return Result;
	}

	namespace
	{
		template<typename T>
		auto ReadEnumValue(const void* ValuePtr) -> uint64
		{
			T Value;
			std::memcpy(&Value, ValuePtr, sizeof(Value));
			if constexpr (std::is_signed_v<T>)
				return static_cast<uint64>(static_cast<int64>(Value));
			else
				return static_cast<uint64>(Value);
		}

		template<typename T>
		auto WriteEnumValue(void* ValuePtr, uint64 Value) -> void
		{
			const T NarrowValue = static_cast<T>(Value);
			std::memcpy(ValuePtr, &NarrowValue, sizeof(NarrowValue));
		}

		auto GetPropertyStruct(const FProperty* Property) -> DStruct*
		{
			const auto* Field = CastField<FStructProperty>(Property);
			return Field ? Field->GetStruct() : nullptr;
		}

		auto PropertyValueFailure(const FProperty* Property, EPropertyValueError Code,
			EPropertyValueOperation Operation, uint32 ArrayIndex = 0) -> std::expected<void, FPropertyValueError>
		{
			FPropertyValueError Error;
			Error.Code = Code;
			Error.Operation = Operation;
			Error.ArrayIndex = ArrayIndex;
			if (Property)
			{
				Error.PropertyName = Property->NamePrivate.ToString();
				Error.ArrayDim = Property->GetArrayDim();
				Error.ValueSize = Property->GetValueSize();
				Error.ValueAlignment = Property->GetValueAlignment();
				if (const auto* Struct = GetPropertyStruct(Property))
					Error.StructName = Struct->GetQualifiedName().ToString();
			}
			return std::unexpected(std::move(Error));
		}

		struct FPropertyIdentityContext
		{
			FPropertyIdentityDiagnostic* Diagnostic = nullptr;
			const FDefaultObjectGraphMap* DefaultGraph = nullptr;
			std::vector<const DStruct*> ActiveStructs;
			bool bPersistent = false;
		};

		auto SetIdentityDiagnostic(
			FPropertyIdentityContext& Context,
			std::string_view Path,
			DurinCodeGen::EPropertyGenFlags Kind,
			EPropertyIdentityReason Reason,
			EPropertyIdentityResult Result
		) -> EPropertyIdentityResult
		{
			if (Context.Diagnostic && Context.Diagnostic->Reason == EPropertyIdentityReason::None)
			{
				Context.Diagnostic->PropertyPath.assign(Path);
				Context.Diagnostic->LogicalKind = Kind;
				Context.Diagnostic->Reason = Reason;
			}
			return Result;
		}

		auto AppendIdentityPath(
			FPropertyIdentityContext& Context,
			std::string_view Path,
			std::string_view Segment,
			DurinCodeGen::EPropertyGenFlags Kind,
			std::string& OutPath
		) -> bool
		{
			if (Path.size() + Segment.size() > PropertyIdentityMaxPathLength)
			{
				SetIdentityDiagnostic(
					Context, Path, Kind, EPropertyIdentityReason::DiagnosticPathLimit,
					EPropertyIdentityResult::Unsupported
				);
				return false;
			}
			OutPath.assign(Path);
			OutPath.append(Segment);
			return true;
		}

		auto HexToken(FByteView Token) -> std::string
		{
			static constexpr char Digits[] = "0123456789abcdef";
			std::string Result;
			Result.reserve(Token.size() * 2 + 2);
			Result.push_back('{');
			for (std::byte ByteValue : Token)
			{
				const uint8 Byte = std::to_integer<uint8>(ByteValue);
				Result.push_back(Digits[Byte >> 4]);
				Result.push_back(Digits[Byte & 0x0f]);
			}
			Result.push_back('}');
			return Result;
		}

	}

	struct Private::FPropertyComparison
	{
		const void* LeftContainer;
		uint32 LeftArrayIndex;
		const void* RightContainer;
		uint32 RightArrayIndex;
		uint32 Depth;
		std::string_view Path;
		FPropertyIdentityContext& Context;

		auto Result(const FProperty& Field, bool Equal) const -> EPropertyIdentityResult
		{
			return Equal ? EPropertyIdentityResult::Identical : SetIdentityDiagnostic(Context, Path, Field.GetKind(),
				EPropertyIdentityReason::ValueMismatch, EPropertyIdentityResult::Different);
		}
	};

	namespace
	{
		auto CompareStructValuesImpl(
			const DStruct* Struct,
			const void* LeftValue,
			const void* RightValue,
			uint32 Depth,
			std::string_view Path,
			FPropertyIdentityContext& Context
		) -> EPropertyIdentityResult;

		auto ComparePropertyValuesImpl(
			const FProperty* Property,
			const void* LeftContainer,
			uint32 LeftArrayIndex,
			const void* RightContainer,
			uint32 RightArrayIndex,
			uint32 Depth,
			std::string_view Path,
			FPropertyIdentityContext& Context
		) -> EPropertyIdentityResult
		{
			using enum EPropertyIdentityResult;
			using enum EPropertyIdentityReason;
			const auto Kind = Property ? Property->GetKind() : DurinCodeGen::EPropertyGenFlags::None;
			if (!Property || !LeftContainer || !RightContainer)
				return SetIdentityDiagnostic(Context, Path, Kind, InvalidInput, Unsupported);
			if (LeftArrayIndex >= Property->GetArrayDim() || RightArrayIndex >= Property->GetArrayDim())
				return SetIdentityDiagnostic(Context, Path, Kind, InvalidArrayIndex, Unsupported);
			if (Depth > PropertyIdentityMaxDepth)
				return SetIdentityDiagnostic(Context, Path, Kind, DepthLimit, Unsupported);

			return Property->CompareValue({LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex, Depth, Path, Context});
		}
	}

	auto FProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		return SetIdentityDiagnostic(Pair.Context, Pair.Path, GetKind(), EPropertyIdentityReason::UnsupportedLogicalKind,
			EPropertyIdentityResult::Unsupported);
	}

	template<typename T>
	static auto ComparePlain(const FProperty& Property, const Private::FPropertyComparison& Pair) -> EPropertyIdentityResult
	{
		const auto* Left = Property.ContainerPtrToValuePtr<T>(Pair.LeftContainer, Pair.LeftArrayIndex);
		const auto* Right = Property.ContainerPtrToValuePtr<T>(Pair.RightContainer, Pair.RightArrayIndex);
		if constexpr (std::is_same_v<T, FName>)
			return Pair.Result(Property, Pair.Context.bPersistent ? Left->Equals(*Right, ENameCase::CaseSensitive) : *Left == *Right);
		else if constexpr (std::is_arithmetic_v<T> || std::is_same_v<T, std::byte>)
			return Pair.Result(Property, std::memcmp(Left, Right, sizeof(T)) == 0);
		else return Pair.Result(Property, *Left == *Right);
	}

#define DURIN_COMPARE_PLAIN(Tag, Native, Base) \
	auto F##Tag##Property::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult \
	{ \
		return ComparePlain<Native>(*this, Pair); \
	}
	DURIN_FOR_EACH_PLAIN_PROPERTY(DURIN_COMPARE_PLAIN)
	DURIN_COMPARE_PLAIN(Blob, FByteBuffer, FProperty)
#undef DURIN_COMPARE_PLAIN

	auto FEnumProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		return Pair.Result(*this, std::memcmp(GetValuePtr(Pair.LeftContainer, Pair.LeftArrayIndex),
			GetValuePtr(Pair.RightContainer, Pair.RightArrayIndex), GetValueSize()) == 0);
	}

	auto FBulkDataProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		return Pair.Result(*this, Identical(GetValuePtr(Pair.LeftContainer, Pair.LeftArrayIndex),
			GetValuePtr(Pair.RightContainer, Pair.RightArrayIndex)));
	}

	auto FObjectProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		const auto* Left = GetObjectPropertyValue(Pair.LeftContainer, Pair.LeftArrayIndex);
		const auto* Right = GetObjectPropertyValue(Pair.RightContainer, Pair.RightArrayIndex);
		const auto* Graph = Pair.Context.DefaultGraph;
		return Pair.Result(*this, Left == Right || (Graph && Graph->AreReferencesEquivalent(Left, Right)));
	}

	auto FWeakObjectProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		const auto* A = GetWeakObjectPtr(Pair.LeftContainer, Pair.LeftArrayIndex);
		const auto* B = GetWeakObjectPtr(Pair.RightContainer, Pair.RightArrayIndex);
		if (!A || !B) return SetIdentityDiagnostic(Pair.Context, Pair.Path, GetKind(), EPropertyIdentityReason::InvalidInput,
			EPropertyIdentityResult::Unsupported);
		const auto* Left = A->Get();
		const auto* Right = B->Get();
		const auto* Graph = Pair.Context.DefaultGraph;
		return Pair.Result(*this, Left == Right || (Graph && Graph->AreReferencesEquivalent(Left, Right)));
	}

	auto FSoftObjectProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		const auto* Left = GetSoftObjectPtr(Pair.LeftContainer, Pair.LeftArrayIndex);
		const auto* Right = GetSoftObjectPtr(Pair.RightContainer, Pair.RightArrayIndex);
		if (!Left || !Right) return SetIdentityDiagnostic(Pair.Context, Pair.Path, GetKind(), EPropertyIdentityReason::InvalidInput,
			EPropertyIdentityResult::Unsupported);
		return Pair.Result(*this, Pair.Context.bPersistent
			? Left->ToSoftObjectPath().ToString() == Right->ToSoftObjectPath().ToString() : *Left == *Right);
	}

	auto FStructProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		return CompareStructValuesImpl(GetStruct(), GetValuePtr(Pair.LeftContainer, Pair.LeftArrayIndex),
			GetValuePtr(Pair.RightContainer, Pair.RightArrayIndex), Pair.Depth, Pair.Path, Pair.Context);
	}

	auto FArrayProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		using enum EPropertyIdentityResult;
		using enum EPropertyIdentityReason;
		const auto& [LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex, Depth, Path, Context] = Pair;
		const auto Kind = GetKind();
		if (!Inner) return SetIdentityDiagnostic(Context, Path, Kind, MissingArrayDescriptor, Unsupported);
		const FConstScriptArrayHelper LeftArray(*this, GetValuePtr(LeftContainer, LeftArrayIndex));
		const FConstScriptArrayHelper RightArray(*this, GetValuePtr(RightContainer, RightArrayIndex));
		const uint64 LeftNum = LeftArray.Num();
		const uint64 RightNum = RightArray.Num();
		if (LeftNum != RightNum)
			return SetIdentityDiagnostic(Context, Path, Kind, ContainerLengthMismatch, Different);
		// Persistent differences are reported at the property path. Other callers
		// need the first differing index, and depth failures still belong to the child.
		if (Context.bPersistent && LeftNum && Depth < PropertyIdentityMaxDepth
			&& Private::HasContiguousNumericLayout(*this))
		{
			const auto Left = Private::GetNumericArrayBytes(*this, LeftContainer, LeftArrayIndex, LeftNum);
			const auto Right = Private::GetNumericArrayBytes(*this, RightContainer, RightArrayIndex, RightNum);
			if (Left.empty() || Right.empty())
				return SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
			return std::memcmp(Left.data(), Right.data(), Left.size()) == 0 ? Identical
				: SetIdentityDiagnostic(Context, Path, Inner->GetKind(), ValueMismatch, Different);
		}
		for (uint64 Index = 0; Index < LeftNum; ++Index)
		{
			const void* LeftElement = LeftArray.GetElement(Index);
			const void* RightElement = RightArray.GetElement(Index);
			std::string ChildPath;
			if (!Context.bPersistent && !AppendIdentityPath(Context, Path, std::format("[{}]", Index),
				Inner->GetKind(), ChildPath)) return Unsupported;
			const auto Result = ComparePropertyValuesImpl(
				Inner, LeftElement, 0, RightElement, 0, Depth + 1, Context.bPersistent ? Path : ChildPath, Context
			);
			if (Result != Identical) return Result;
		}
		return Identical;
	}

	auto FMapProperty::CompareValue(const Private::FPropertyComparison& Pair) const -> EPropertyIdentityResult
	{
		using enum EPropertyIdentityResult;
		using enum EPropertyIdentityReason;
		const auto& [LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex, Depth, Path, Context] = Pair;
		const auto Kind = GetKind();
		FProperty* KeyProperty = GetKeyProp();
		FProperty* ValueProperty = GetValueProp();
		if (!KeyProperty || !ValueProperty)
			return SetIdentityDiagnostic(Context, Path, Kind, MissingMapDescriptor, Unsupported);
		const FConstScriptMapHelper LeftMap(*this, GetValuePtr(LeftContainer, LeftArrayIndex));
		const FConstScriptMapHelper RightMap(*this, GetValuePtr(RightContainer, RightArrayIndex));
		const uint64 LeftNum = LeftMap.Num();
		const uint64 RightNum = RightMap.Num();
		if (LeftNum != RightNum)
			return SetIdentityDiagnostic(Context, Path, Kind, ContainerLengthMismatch, Different);

		// With exact native key equality, the count and one lookup per live
		// key establish membership. Persistent diagnostics need no key path.
		if (Context.bPersistent && Binding().bCanonicalLookup
			&& !KeyProperty->HasValueAccessors() && !KeyProperty->GetOffset()
			&& (DurinCodeGen::IsIntegralKind(KeyProperty->GetKind())
				|| KeyProperty->IsA<FStringProperty>()))
		{
			auto Result = Identical;
			uint64 Visited = 0;
			auto Compare = [&](const void* Key, const void* Value) {
				++Visited;
				const void* Default = nullptr;
				const auto Found = RightMap.FindValue(Key, &Default);
				if (Found == EContainerOpResult::NotFound)
					Result = SetIdentityDiagnostic(Context, Path, Kind, MapKeyMissing, Different);
				else if (Found != EContainerOpResult::Success)
					Result = SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
				else
					Result = ComparePropertyValuesImpl(ValueProperty, Value, 0, Default, 0, Depth + 1, Path, Context);
				return Result == Identical;
			};
			auto Visit = [](void* Raw, const void* Key, const void* Value) {
				return (*static_cast<decltype(Compare)*>(Raw))(Key, Value);
			};
			if (LeftMap.Visit(Visit, &Compare) != EContainerOpResult::Success
				|| (Result == Identical && Visited != LeftNum))
				return SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
			return Result;
		}

		Private::FCanonicalMapEntries Live;
		if (!Live.Collect(*this, LeftContainer, LeftArrayIndex, LeftNum) || !Live.BuildKeys())
			return SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
		if (Context.bPersistent)
		{
			// Native lookup may equate keys whose persisted tokens differ.
			Private::FCanonicalMapEntries Defaults;
			if (!Defaults.Collect(*this, RightContainer, RightArrayIndex, RightNum))
				return SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
			const auto* Matched = Defaults.MatchKeys(Live.Keys);
			if (!Matched)
			{
				if (Defaults.Error) return SetIdentityDiagnostic(Context, Path, Kind, ContainerOperationFailed, Unsupported);
				return SetIdentityDiagnostic(Context, Path, Kind, MapKeyMissing, Different);
			}
			for (size_t Index = 0; Index < LeftNum; ++Index)
			{
				const void* Left = Live.Entries[Live.Keys.Order[Index].Index].Value;
				const void* Right = Defaults.Entries[Matched->Order[Index].Index].Value;
				const auto Result = ComparePropertyValuesImpl(ValueProperty, Left, 0, Right, 0, Depth + 1, Path, Context);
				if (Result != Identical) return Result;
			}
			return Identical;
		}
		for (const auto& Key : Live.Keys.Order)
		{
			const auto& Entry = Live.Entries[Key.Index];
			const std::string Segment = HexToken(Live.Keys.Token(Key));
			std::string ChildPath;
			if (!AppendIdentityPath(Context, Path, Segment, ValueProperty->GetKind(), ChildPath)) return Unsupported;
			const void* RightValue = nullptr;
			const EContainerOpResult Lookup = RightMap.FindValue(Entry.Key, &RightValue);
			if (Lookup == EContainerOpResult::NotFound)
				return SetIdentityDiagnostic(Context, ChildPath, Kind, MapKeyMissing, Different);
			if (Lookup != EContainerOpResult::Success)
				return SetIdentityDiagnostic(Context, ChildPath, Kind, ContainerOperationFailed, Unsupported);
			const auto Result = ComparePropertyValuesImpl(
				ValueProperty, Entry.Value, 0, RightValue, 0, Depth + 1, ChildPath, Context
			);
			if (Result != Identical) return Result;
		}
		return Identical;
	}

	namespace
	{
		auto CompareStructValuesImpl(
			const DStruct* Struct,
			const void* LeftValue,
			const void* RightValue,
			uint32 Depth,
			std::string_view Path,
			FPropertyIdentityContext& Context
		) -> EPropertyIdentityResult
		{
			using enum EPropertyIdentityResult;
			using enum EPropertyIdentityReason;
			constexpr auto Kind = DurinCodeGen::EPropertyGenFlags::Struct;
			if (!Struct) return SetIdentityDiagnostic(Context, Path, Kind, MissingStructDescriptor, Unsupported);
			if (!LeftValue || !RightValue) return SetIdentityDiagnostic(Context, Path, Kind, InvalidInput, Unsupported);
			if (Depth > PropertyIdentityMaxDepth) return SetIdentityDiagnostic(Context, Path, Kind, DepthLimit, Unsupported);
			if (!Struct->HasCompleteAuthoredFields())
				return SetIdentityDiagnostic(Context, Path, Kind, IncompleteAuthoredFields, Unsupported);
			if (std::ranges::contains(Context.ActiveStructs, Struct))
				return SetIdentityDiagnostic(Context, Path, Kind, DescriptorCycle, Unsupported);
			if (Struct->HasIdentical())
				return Struct->GetOps().Identical(LeftValue, RightValue)
					? Identical : SetIdentityDiagnostic(Context, Path, Kind, ValueMismatch, Different);

			Context.ActiveStructs.push_back(Struct);
			EPropertyIdentityResult Result = Identical;
			Struct->ForEachProperty([&](FProperty* Field) {
				if (Result != Identical || !Field || Field->HasAnyPropertyFlags(EPropertyFlags::Transient)
					|| (Context.bPersistent && Field->IsDeprecated())) return;
				for (uint32 Index = 0; Index < Field->GetArrayDim(); ++Index)
				{
					const std::string Segment = std::format(
						".{}{}", Field->NamePrivate.ToString(),
						Field->GetArrayDim() > 1 ? std::format("[{}]", Index) : std::string{}
					);
					std::string ChildPath;
					if (!AppendIdentityPath(Context, Path, Segment, Field->GetKind(), ChildPath))
					{
						Result = Unsupported;
						break;
					}
					Result = ComparePropertyValuesImpl(
						Field, LeftValue, Index, RightValue, Index, Depth + 1, ChildPath, Context
					);
				}
			}, EPropertyScope::DeclaredOnly);
			Context.ActiveStructs.pop_back();
			return Result;
		}
	} // namespace

	auto FProperty::StaticClass() -> const FFieldClass*
	{
		static const FFieldClass Type("Property", FField::StaticClass());
		return &Type;
	}

	auto FNumericProperty::StaticClass() -> const FFieldClass*
	{
		static const FFieldClass Type("NumericProperty", FProperty::StaticClass());
		return &Type;
	}

	auto FObjectPropertyBase::StaticClass() -> const FFieldClass*
	{
		static const FFieldClass Type("ObjectPropertyBase", FProperty::StaticClass());
		return &Type;
	}

#define DURIN_DEFINE_PROPERTY_CLASS(Tag, Native, Base) \
	auto F##Tag##Property::StaticClass() -> const FFieldClass* \
	{ \
		static const FFieldClass Type(#Tag "Property", Base::StaticClass(), DurinCodeGen::EPropertyGenFlags::Tag); \
		return &Type; \
	}

	DURIN_FOR_EACH_PLAIN_PROPERTY(DURIN_DEFINE_PROPERTY_CLASS)
	DURIN_DEFINE_PROPERTY_CLASS(Blob, void, FProperty)
	DURIN_DEFINE_PROPERTY_CLASS(BulkData, void, FProperty)
	DURIN_DEFINE_PROPERTY_CLASS(Enum, void, FProperty)
	DURIN_DEFINE_PROPERTY_CLASS(Object, void, FObjectPropertyBase)
	DURIN_DEFINE_PROPERTY_CLASS(SoftObject, void, FObjectPropertyBase)
	DURIN_DEFINE_PROPERTY_CLASS(WeakObject, void, FObjectPropertyBase)
	DURIN_DEFINE_PROPERTY_CLASS(Struct, void, FProperty)
	DURIN_DEFINE_PROPERTY_CLASS(Map, void, FProperty)
	DURIN_DEFINE_PROPERTY_CLASS(Array, void, FProperty)
#undef DURIN_DEFINE_PROPERTY_CLASS

	FProperty::FProperty(FFieldVariant InOwner, FName InName, EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags, uint16 InArrayDim, uint32 InOffset, uint16 InElementSize,
		const FStorageOps* InStorageOps)
		: FProperty(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InStorageOps)
	{
	}

	FProperty::FProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		const FFieldClass* InClass,
		const FStorageOps* InStorageOps
	)
		: FField(InOwner, InName, InObjectFlags, InClass)
		, PropertyFlags(InPropertyFlags)
		, ArrayDim(InArrayDim)
		, ElementSize(InElementSize)
		, Offset(InOffset)
		, StorageOps(InStorageOps)
	{
	}

	auto FProperty::SetLegacyNames(std::span<const char* const> InLegacyNames) -> void
	{
		CheckMutable();
		if (InLegacyNames.empty())
		{
			LegacyNames.reset();
			return;
		}
		auto Names = std::make_unique<std::vector<FName>>();
		Names->reserve(InLegacyNames.size());
		for (const char* LegacyName : InLegacyNames)
		{
			const FName Name(LegacyName ? LegacyName : "");
			check(!Name.IsNone());
			Names->push_back(Name);
		}
		LegacyNames = std::move(Names);
	}

	auto FProperty::GetValueOps() const -> const FValueOps&
	{
		if (StorageOps) return *StorageOps;
		if (const auto* Struct = GetPropertyStruct(this)) return Struct->GetOps();
		static constexpr FValueOps Empty{};
		return Empty;
	}

	auto FProperty::GetValueSize() const -> uint32
	{
		if (StorageOps) return StorageOps->ValueSize;
		if (const auto* Struct = GetPropertyStruct(this)) return Struct->GetStructureSize();
		return ElementSize;
	}

	auto FProperty::GetValueAlignment() const -> uint32
	{
		if (StorageOps) return StorageOps->ValueAlignment;
		if (const auto* Struct = GetPropertyStruct(this)) return Struct->GetMinAlignment();
		return 0;
	}

	auto FProperty::CanDefaultConstructValue() const -> bool
	{
		return GetValueOps().DefaultConstruct != nullptr;
	}

	auto FProperty::CanDestroyValue() const -> bool
	{
		return GetValueOps().CanDestroy();
	}

	auto FProperty::CanCopyConstructValue() const -> bool
	{
		return GetValueOps().CopyConstruct != nullptr;
	}

	auto FProperty::CanCopyAssignValue() const -> bool
	{
		return GetValueOps().CopyAssign != nullptr;
	}

	auto FProperty::InitializeValue(void* Memory) const -> std::expected<void, FPropertyValueError>
	{
		if (!Memory) return PropertyValueFailure(this, EPropertyValueError::NullValue, EPropertyValueOperation::DefaultConstruct);
		const auto& Ops = GetValueOps();
		if (!Ops.DefaultConstruct || !Ops.CanDestroy())
			return PropertyValueFailure(this, EPropertyValueError::UnavailableOperation, EPropertyValueOperation::DefaultConstruct);
		Ops.DefaultConstruct(Memory);
		return {};
	}

	auto FProperty::DestroyValue(void* Memory) const -> void
	{
		if (!Memory) return;
		if (const auto Destroy = GetValueOps().Destroy) Destroy(Memory);
	}

	auto FProperty::CopyConstructValue(void* Destination, const void* Source) const -> std::expected<void, FPropertyValueError>
	{
		if (!Destination || !Source) return PropertyValueFailure(this, EPropertyValueError::NullValue, EPropertyValueOperation::CopyConstruct);
		const auto& Ops = GetValueOps();
		if (!Ops.CopyConstruct || !Ops.CanDestroy())
			return PropertyValueFailure(this, EPropertyValueError::UnavailableOperation, EPropertyValueOperation::CopyConstruct);
		try
		{
			Ops.CopyConstruct(Destination, Source);
		}
		catch (...)
		{
			return PropertyValueFailure(this, EPropertyValueError::CopyFailed, EPropertyValueOperation::CopyConstruct);
		}
		return {};
	}

	auto FProperty::CopyAssignValue(void* Destination, const void* Source) const -> std::expected<void, FPropertyValueError>
	{
		if (!Destination || !Source) return PropertyValueFailure(this, EPropertyValueError::NullValue, EPropertyValueOperation::CopyAssign);
		const auto Copy = GetValueOps().CopyAssign;
		if (!Copy)
			return PropertyValueFailure(this, EPropertyValueError::UnavailableOperation, EPropertyValueOperation::CopyAssign);
		try
		{
			Copy(Destination, Source);
		}
		catch (...)
		{
			return PropertyValueFailure(this, EPropertyValueError::CopyFailed, EPropertyValueOperation::CopyAssign);
		}
		return {};
	}

	FReflectedValueStorage::~FReflectedValueStorage()
	{
		Reset();
	}

	FReflectedValueStorage::FReflectedValueStorage(FReflectedValueStorage&& Other) noexcept
		: Property(Other.Property)
		, ArrayIndex(Other.ArrayIndex)
		, Memory(Other.Memory)
		, Value(Other.Value)
		, Alignment(Other.Alignment)
		, bLive(Other.bLive)
	{
		Other.Property = nullptr;
		Other.Memory = nullptr;
		Other.Value = nullptr;
		Other.bLive = false;
	}

	auto FReflectedValueStorage::operator=(FReflectedValueStorage&& Other) noexcept -> FReflectedValueStorage&
	{
		if (this == &Other) return *this;
		Reset();
		Property = Other.Property;
		ArrayIndex = Other.ArrayIndex;
		Memory = Other.Memory;
		Value = Other.Value;
		Alignment = Other.Alignment;
		bLive = Other.bLive;
		Other.Property = nullptr;
		Other.Memory = nullptr;
		Other.Value = nullptr;
		Other.bLive = false;
		return *this;
	}

	auto FReflectedValueStorage::DefaultConstruct(const FProperty* InProperty, uint32 InArrayIndex) -> std::expected<void, FPropertyValueError>
	{
		return Construct(InProperty, InArrayIndex, EPropertyValueOperation::DefaultConstruct, nullptr);
	}

	auto FReflectedValueStorage::CopyConstruct(const FProperty* InProperty, const void* SourceValue,
		uint32 InArrayIndex) -> std::expected<void, FPropertyValueError>
	{
		return Construct(InProperty, InArrayIndex, EPropertyValueOperation::CopyConstruct, SourceValue);
	}

	auto FReflectedValueStorage::ConstructStandalone(const FProperty& InProperty, const void* SourceValue)
		-> std::expected<void, FPropertyValueError>
	{
		return Construct(&InProperty, std::nullopt, SourceValue ? EPropertyValueOperation::CopyConstruct
			: EPropertyValueOperation::DefaultConstruct, SourceValue);
	}

	auto FReflectedValueStorage::Construct(const FProperty* InProperty, std::optional<uint32> Index,
		EPropertyValueOperation Operation, const void* SourceValue) -> std::expected<void, FPropertyValueError>
	{
		using C = EPropertyValueError;
		constexpr auto Storage = EPropertyValueOperation::Storage;
		const uint32 Requested = Index.value_or(0);
		if (Memory || Value) return Fail(C::StorageAlreadyLive, Operation, Requested);
		Property = InProperty;
		if (!Property) return Fail(C::NullProperty, Operation, Requested);
		const bool Copy = Operation == EPropertyValueOperation::CopyConstruct;
		if (Copy && !SourceValue) return Fail(C::NullValue, Operation, Requested);
		if (!Property->CanDestroyValue() || !(Copy ? Property->CanCopyConstructValue() : Property->CanDefaultConstructValue()))
			return Fail(C::UnavailableOperation, Operation, Requested);
		if (Index && Property->HasValueAccessors()) return Fail(C::CustomAccessorStorage, Storage, Requested);
		if (Requested >= Property->GetArrayDim()) return Fail(C::InvalidArrayIndex, Storage, Requested);
		if (!Property->GetValueSize() || !Property->GetValueAlignment()) return Fail(C::InvalidLayout, Storage, Requested);

		ArrayIndex = Requested;
		Alignment = std::max<size_t>(Property->GetValueAlignment(), __STDCPP_DEFAULT_NEW_ALIGNMENT__);
		const size_t Offset = Index ? Property->GetOffset() + static_cast<size_t>(Property->GetElementSize()) * Requested : 0;
		try
		{
			void* Allocation = ::operator new(Offset + Property->GetValueSize(), std::align_val_t(Alignment));
			Memory = Index ? Allocation : nullptr;
			Value = Index ? Property->GetValuePtr(Memory, Requested) : Allocation;
			auto Result = Copy ? Property->CopyConstructValue(Value, SourceValue) : Property->InitializeValue(Value);
			if (!Result)
			{
				Result.error().ArrayIndex = Requested;
				Reset();
				return Result;
			}
			bLive = true;
			return {};
		}
		catch (...)
		{
			auto Failure = Fail(C::ConstructionFailed, Operation, Requested);
			Reset();
			return Failure;
		}
	}

	auto FReflectedValueStorage::CopyAssign(const void* SourceValue) -> std::expected<void, FPropertyValueError>
	{
		using C = EPropertyValueError;
		constexpr auto Op = EPropertyValueOperation::CopyAssign;
		if (!bLive || !Property) return Fail(C::StorageNotLive, Op, ArrayIndex);
		if (!SourceValue) return Fail(C::NullValue, Op, ArrayIndex);
		if (!Property->CanCopyAssignValue()) return Fail(C::UnavailableOperation, Op, ArrayIndex);
		auto Result = Property->CopyAssignValue(Value, SourceValue);
		if (!Result) Result.error().ArrayIndex = ArrayIndex;
		return Result;
	}

	auto FReflectedValueStorage::Reset() -> void
	{
		if (bLive && Property) Property->DestroyValue(Value);
		if (Value) ::operator delete(Memory ? Memory : Value, std::align_val_t(Alignment));
		Property = nullptr;
		ArrayIndex = 0;
		Memory = nullptr;
		Value = nullptr;
		Alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
		bLive = false;
	}

	auto FReflectedValueStorage::Fail(EPropertyValueError Code, EPropertyValueOperation Operation,
		uint32 RequestedIndex) const -> std::expected<void, FPropertyValueError>
	{
		return PropertyValueFailure(Property, Code, Operation, RequestedIndex);
	}

	auto ToString(const FPropertyValueError& Error) -> std::string
	{
		if (!Error.HasError()) return {};
		if (Error.Code == EPropertyValueError::ConstructionFailed) return "Reflected value construction failed.";
		if (Error.Code == EPropertyValueError::CopyFailed)
			return Error.Operation == EPropertyValueOperation::CopyConstruct
				? "ReflectedValueCopyFailed: copy construction failed."
				: "ReflectedValueCopyFailed: copy assignment failed.";
		std::string_view Operation;
		switch (Error.Operation)
		{
		case EPropertyValueOperation::Storage: Operation = "Storage"; break;
		case EPropertyValueOperation::DefaultConstruct: Operation = "DefaultConstruct"; break;
		case EPropertyValueOperation::CopyConstruct: Operation = "CopyConstruct"; break;
		case EPropertyValueOperation::CopyAssign: Operation = "CopyAssign"; break;
		}
		if (!Error.StructName.empty())
			return std::format("DStructOperationUnavailable: {} is unavailable for '{}'.", Operation, Error.StructName);
		return std::format("ReflectedValueOperationUnavailable: {} is unavailable for property '{}'.",
			Operation, Error.PropertyName.empty() ? "<null>" : Error.PropertyName);
	}

	auto ComparePropertyValues(
		const FProperty* Property,
		const void* LeftContainer,
		uint32 LeftArrayIndex,
		const void* RightContainer,
		uint32 RightArrayIndex,
		FPropertyIdentityDiagnostic* OutDiagnostic
	) -> EPropertyIdentityResult
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		FPropertyIdentityContext Context{OutDiagnostic, nullptr};
		std::string Path = Property ? Property->NamePrivate.ToString() : std::string("<null>");
		if (Property && Property->GetArrayDim() > 1) Path += std::format("[{}]", LeftArrayIndex);
		if (Path.size() > PropertyIdentityMaxPathLength)
			return SetIdentityDiagnostic(
				Context, std::string_view(Path).substr(0, PropertyIdentityMaxPathLength),
				Property ? Property->GetKind() : DurinCodeGen::EPropertyGenFlags::None,
				EPropertyIdentityReason::DiagnosticPathLimit, EPropertyIdentityResult::Unsupported
			);
		return ComparePropertyValuesImpl(
			Property, LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex, 0, Path, Context
		);
	}

	// A tag covers the entire fixed array. Keep persisted spelling separate
	// from editor identity while sharing scalar, container and graph semantics.
	auto Private::ComparePersistentProperty(const FProperty& Property, const void* Live, const void* Defaults,
		const FDefaultObjectGraphMap& Graph, FPropertyIdentityDiagnostic& Diagnostic) -> EPropertyIdentityResult
	{
		FPropertyIdentityContext Context{.Diagnostic = &Diagnostic, .DefaultGraph = &Graph, .bPersistent = true};
		const auto Name = Property.NamePrivate.ToString();
		for (uint32 Index = 0; Index < Property.GetArrayDim(); ++Index)
		{
			const auto Result = ComparePropertyValuesImpl(&Property, Live, Index, Defaults, Index, 0, Name, Context);
			if (Result != EPropertyIdentityResult::Identical) return Result;
		}
		return EPropertyIdentityResult::Identical;
	}

	auto ComparePropertyValuesWithDefaultGraph(
		const FProperty* Property,
		const void* LeftContainer,
		uint32 LeftArrayIndex,
		const void* RightContainer,
		uint32 RightArrayIndex,
		const FDefaultObjectGraphMap& DefaultGraph,
		FPropertyIdentityDiagnostic* OutDiagnostic
	) -> EPropertyIdentityResult
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		FPropertyIdentityContext Context{OutDiagnostic, &DefaultGraph};
		std::string Path = Property ? Property->NamePrivate.ToString() : std::string("<null>");
		if (Property && Property->GetArrayDim() > 1) Path += std::format("[{}]", LeftArrayIndex);
		if (Path.size() > PropertyIdentityMaxPathLength)
			return SetIdentityDiagnostic(
				Context, std::string_view(Path).substr(0, PropertyIdentityMaxPathLength),
				Property ? Property->GetKind() : DurinCodeGen::EPropertyGenFlags::None,
				EPropertyIdentityReason::DiagnosticPathLimit, EPropertyIdentityResult::Unsupported
			);
		return ComparePropertyValuesImpl(
			Property, LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex, 0, Path, Context
		);
	}

	auto CompareObjectPropertyToClassDefault(
		const FProperty* Property,
		const DObject* LiveObject,
		uint32 ArrayIndex,
		const FDefaultObjectGraphMap& DefaultGraph,
		FPropertyIdentityDiagnostic* OutDiagnostic
	) -> EPropertyIdentityResult
	{
		DClass* PropertyOwner = Property ? Cast<DClass>(Property->GetOwnerVariant().ToDObject()) : nullptr;
		if (!Property || !LiveObject || !LiveObject->GetClass() || !PropertyOwner
			|| !LiveObject->GetClass()->IsChildOf(PropertyOwner)
			|| LiveObject->IsTemplateObject() || ArrayIndex >= Property->GetArrayDim())
		{
			if (OutDiagnostic)
			{
				OutDiagnostic->Reset();
				OutDiagnostic->PropertyPath = Property ? Property->NamePrivate.ToString() : "<null>";
				OutDiagnostic->LogicalKind = Property ? Property->GetKind() : DurinCodeGen::EPropertyGenFlags::None;
				OutDiagnostic->Reason = EPropertyIdentityReason::InvalidInput;
			}
			return EPropertyIdentityResult::Unsupported;
		}
		const DObject* DefaultObject = LiveObject->GetClass()->GetDefaultObject();
		if (!DefaultObject || DefaultGraph.FindInstance(DefaultObject) != LiveObject)
		{
			if (OutDiagnostic)
			{
				OutDiagnostic->Reset();
				OutDiagnostic->PropertyPath = Property->NamePrivate.ToString();
				OutDiagnostic->LogicalKind = Property->GetKind();
				OutDiagnostic->Reason = EPropertyIdentityReason::InvalidInput;
			}
			return EPropertyIdentityResult::Unsupported;
		}
		return ComparePropertyValuesWithDefaultGraph(
			Property, DefaultObject, ArrayIndex, LiveObject, ArrayIndex, DefaultGraph, OutDiagnostic
		);
	}

	auto CompareStructValues(
		const DStruct* Struct,
		const void* LeftValue,
		const void* RightValue,
		FPropertyIdentityDiagnostic* OutDiagnostic
	) -> EPropertyIdentityResult
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		FPropertyIdentityContext Context{OutDiagnostic, nullptr};
		const std::string Path = Struct ? Struct->GetQualifiedName().ToString() : std::string("<null>");
		return CompareStructValuesImpl(Struct, LeftValue, RightValue, 0, Path, Context);
	}

	auto ArePropertyValuesIdentical(
		const FProperty* Property,
		const void* LeftContainer,
		uint32 LeftArrayIndex,
		const void* RightContainer,
		uint32 RightArrayIndex
	) -> bool
	{
		return ComparePropertyValues(
			Property, LeftContainer, LeftArrayIndex, RightContainer, RightArrayIndex
		) == EPropertyIdentityResult::Identical;
	}

	FEnumProperty::FEnumProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		DEnum* InReferencedEnum, const FStorageOps* InStorageOps
	)
		: FProperty(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InStorageOps ? InStorageOps : Private::EnumStorageOps(InReferencedEnum))
		, ReferencedEnum(InReferencedEnum)
	{
	}

	auto FEnumProperty::GetUnderlyingType() const -> DurinCodeGen::EEnumUnderlyingType
	{
		return ReferencedEnum ? ReferencedEnum->GetUnderlyingType() : DurinCodeGen::EEnumUnderlyingType::Unknown;
	}

	auto FEnumProperty::GetValueAsUInt64(const void* Container, uint32 ArrayIndex) const -> uint64
	{
		const void* ValuePtr = GetValuePtr(Container, ArrayIndex);
		switch (GetUnderlyingType())
		{
		case DurinCodeGen::EEnumUnderlyingType::Int8: return ReadEnumValue<int8>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::Int16: return ReadEnumValue<int16>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::Int32: return ReadEnumValue<int32>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::Int64: return ReadEnumValue<int64>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::UInt8: return ReadEnumValue<uint8>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::UInt16: return ReadEnumValue<uint16>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::UInt32: return ReadEnumValue<uint32>(ValuePtr);
		case DurinCodeGen::EEnumUnderlyingType::UInt64: return ReadEnumValue<uint64>(ValuePtr);
		default: return 0;
		}
	}

	auto FEnumProperty::SetValueFromUInt64(void* Container, uint64 Value, uint32 ArrayIndex) const -> void
	{
		void* ValuePtr = GetValuePtr(Container, ArrayIndex);
		switch (GetUnderlyingType())
		{
		case DurinCodeGen::EEnumUnderlyingType::Int8:
		case DurinCodeGen::EEnumUnderlyingType::UInt8:
			WriteEnumValue<uint8>(ValuePtr, Value);
			break;
		case DurinCodeGen::EEnumUnderlyingType::Int16:
		case DurinCodeGen::EEnumUnderlyingType::UInt16:
			WriteEnumValue<uint16>(ValuePtr, Value);
			break;
		case DurinCodeGen::EEnumUnderlyingType::Int32:
		case DurinCodeGen::EEnumUnderlyingType::UInt32:
			WriteEnumValue<uint32>(ValuePtr, Value);
			break;
		case DurinCodeGen::EEnumUnderlyingType::Int64:
		case DurinCodeGen::EEnumUnderlyingType::UInt64:
			WriteEnumValue<uint64>(ValuePtr, Value);
			break;
		default: break;
		}
	}

	FObjectProperty::FObjectProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		DClass* InReferencedClass,
		bool bInIsObjectPtrWrapper,
		FReadObjectValue InReadObjectValue,
		FWriteObjectValue InWriteObjectValue, const FStorageOps* InStorageOps
	)
		: FObjectPropertyBase(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InReferencedClass,
			InStorageOps ? InStorageOps : (bInIsObjectPtrWrapper ? &TNativeValueOps<TObjectPtr<DObject>> : &TNativeValueOps<DObject*>))
		, bIsObjectPtrWrapper(bInIsObjectPtrWrapper)
		, ReadObjectValue(InReadObjectValue)
		, WriteObjectValue(InWriteObjectValue)
	{
	}

	auto FObjectProperty::GetObjectPropertyValue(const void* Container, uint32 ArrayIndex) const -> DObject*
	{
		return ReadObjectValue ? ReadObjectValue(GetValuePtr(Container, ArrayIndex)) : nullptr;
	}

	auto FObjectProperty::SetObjectPropertyValue(void* Container, DObject* Value, uint32 ArrayIndex) const -> void
	{
		if (WriteObjectValue) WriteObjectValue(GetValuePtr(Container, ArrayIndex), Value);
	}

	FSoftObjectProperty::FSoftObjectProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		DClass* InExpectedClass,
		FMutableSoftValueAccessor InMutableSoftValueAccessor,
		FConstSoftValueAccessor InConstSoftValueAccessor, const FStorageOps* InStorageOps
	)
		: FObjectPropertyBase(
			  InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InExpectedClass,
			InStorageOps ? InStorageOps : &TNativeValueOps<TSoftObjectPtr<DObject>>
		  )
		, MutableSoftValueAccessor(InMutableSoftValueAccessor)
		, ConstSoftValueAccessor(InConstSoftValueAccessor)
	{
	}

	auto FSoftObjectProperty::GetSoftObjectPtr(void* Container, uint32 ArrayIndex) const -> FSoftObjectPtr*
	{
		return Container && MutableSoftValueAccessor ? MutableSoftValueAccessor(GetValuePtr(Container, ArrayIndex)) : nullptr;
	}

	auto FSoftObjectProperty::GetSoftObjectPtr(const void* Container, uint32 ArrayIndex) const -> const FSoftObjectPtr*
	{
		return Container && ConstSoftValueAccessor ? ConstSoftValueAccessor(GetValuePtr(Container, ArrayIndex)) : nullptr;
	}

	FWeakObjectProperty::FWeakObjectProperty(
		FFieldVariant InOwner, FName InName, EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags, uint16 InArrayDim, uint32 InOffset,
		uint16 InElementSize, DClass* InExpectedClass,
		FMutableWeakValueAccessor InMutableWeakValueAccessor,
		FConstWeakValueAccessor InConstWeakValueAccessor, const FStorageOps* InStorageOps)
		: FObjectPropertyBase(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset,
			InElementSize, StaticClass(), InExpectedClass,
			InStorageOps ? InStorageOps : &TNativeValueOps<TWeakObjectPtr<DObject>>)
		, MutableWeakValueAccessor(InMutableWeakValueAccessor)
		, ConstWeakValueAccessor(InConstWeakValueAccessor)
	{
	}

	auto FWeakObjectProperty::GetWeakObjectPtr(void* Container, uint32 ArrayIndex) const -> FWeakObjectPtr*
	{
		return Container && MutableWeakValueAccessor ? MutableWeakValueAccessor(GetValuePtr(Container, ArrayIndex)) : nullptr;
	}

	auto FWeakObjectProperty::GetWeakObjectPtr(const void* Container, uint32 ArrayIndex) const -> const FWeakObjectPtr*
	{
		return Container && ConstWeakValueAccessor ? ConstWeakValueAccessor(GetValuePtr(Container, ArrayIndex)) : nullptr;
	}

	FStructProperty::FStructProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		DStruct* InStruct
	)
		: FProperty(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset,
			static_cast<uint16>(InStruct->GetStructureSize()), StaticClass(), nullptr)
		, Struct(InStruct)
	{
	}

	FArrayProperty::FArrayProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		const FArrayBinding* InOps
	)
		: FProperty(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InOps)
	{
		check(InOps && InOps->ValueSize == InElementSize);
	}

	FMapProperty::FMapProperty(
		FFieldVariant InOwner,
		FName InName,
		EObjectFlags InObjectFlags,
		EPropertyFlags InPropertyFlags,
		uint16 InArrayDim,
		uint32 InOffset,
		uint16 InElementSize,
		const FMapBinding* InOps
	)
		: FProperty(InOwner, InName, InObjectFlags, InPropertyFlags, InArrayDim, InOffset, InElementSize,
			StaticClass(), InOps)
	{
		check(InOps && InOps->ValueSize == InElementSize);
	}

	namespace
	{
		auto FailCanonicalToken(EReflectedMapKeyError Code, const FProperty* Property,
			uint32 ArrayIndex = 0) -> std::expected<void, FReflectedMapKeyError>
		{
			FReflectedMapKeyError Error;
			Error.Code = Code;
			Error.ArrayIndex = ArrayIndex;
			if (Property)
			{
				Error.Kind = Property->GetKind();
				Error.PropertyName = Property->NamePrivate.ToString();
				Error.ArrayDim = Property->GetArrayDim();
				Error.Route.push_back({Error.PropertyName, ArrayIndex});
			}
			return std::unexpected(std::move(Error));
		}

		auto CanonicalKind(DurinCodeGen::EPropertyGenFlags Kind)
			-> std::optional<ObjectPackage::ECanonicalMapKeyKind>
		{
			using EPropertyKind = DurinCodeGen::EPropertyGenFlags;
			using ETokenKind = ObjectPackage::ECanonicalMapKeyKind;
			switch (Kind)
			{
			case EPropertyKind::Bool: return ETokenKind::Bool;
			case EPropertyKind::Int8: return ETokenKind::I8;
			case EPropertyKind::Int16: return ETokenKind::I16;
			case EPropertyKind::Int32: return ETokenKind::I32;
			case EPropertyKind::Int64: return ETokenKind::I64;
			case EPropertyKind::UInt8: return ETokenKind::U8;
			case EPropertyKind::UInt16: return ETokenKind::U16;
			case EPropertyKind::UInt32: return ETokenKind::U32;
			case EPropertyKind::UInt64: return ETokenKind::U64;
			case EPropertyKind::Float: return ETokenKind::F32;
			case EPropertyKind::Double: return ETokenKind::F64;
			case EPropertyKind::String: return ETokenKind::String;
			case EPropertyKind::Enum: return ETokenKind::Enum;
			case EPropertyKind::Struct: return ETokenKind::Struct;
			case EPropertyKind::Name: return ETokenKind::Name;
			case EPropertyKind::Guid: return ETokenKind::Guid;
			case EPropertyKind::Byte: return ETokenKind::Byte;
			default: return std::nullopt;
			}
		}

		auto SupportsCanonicalFields(const DStruct* Struct) -> bool
		{
			return Struct && Struct->HasCompleteAuthoredFields() && !Struct->HasIdentical() && !Struct->HasSerializer();
		}

		auto AppendCanonicalProperty(const FProperty* Property, const void* Container,
			uint32 ArrayIndex, ObjectPackage::FCanonicalMapKeyWriter& Writer) -> std::expected<void, FReflectedMapKeyError>
		{
			using EWidth = ObjectPackage::ECanonicalIntegerWidth;
			if (!Property) return FailCanonicalToken(EReflectedMapKeyError::NullProperty, Property, ArrayIndex);
			if (!Container) return FailCanonicalToken(EReflectedMapKeyError::NullContainer, Property, ArrayIndex);
			if (ArrayIndex >= Property->GetArrayDim())
				return FailCanonicalToken(EReflectedMapKeyError::InvalidArrayIndex, Property, ArrayIndex);
			const auto Tag = CanonicalKind(Property->GetKind());
			if (!Tag)
				return FailCanonicalToken(EReflectedMapKeyError::UnsupportedKind, Property, ArrayIndex);
			Writer.WriteType(*Tag);
			const void* Value = Property->GetValuePtr(Container, ArrayIndex);
			using ETokenKind = ObjectPackage::ECanonicalMapKeyKind;
			switch (*Tag)
			{
			case ETokenKind::Bool: Writer.WriteBool(*static_cast<const bool*>(Value)); return {};
			case ETokenKind::I8: Writer.WriteSigned(*static_cast<const int8*>(Value), EWidth::One); return {};
			case ETokenKind::I16: Writer.WriteSigned(*static_cast<const int16*>(Value), EWidth::Two); return {};
			case ETokenKind::I32: Writer.WriteSigned(*static_cast<const int32*>(Value), EWidth::Four); return {};
			case ETokenKind::I64: Writer.WriteSigned(*static_cast<const int64*>(Value), EWidth::Eight); return {};
			case ETokenKind::U8: Writer.WriteUnsigned(*static_cast<const uint8*>(Value), EWidth::One); return {};
			case ETokenKind::U16: Writer.WriteUnsigned(*static_cast<const uint16*>(Value), EWidth::Two); return {};
			case ETokenKind::U32: Writer.WriteUnsigned(*static_cast<const uint32*>(Value), EWidth::Four); return {};
			case ETokenKind::U64: Writer.WriteUnsigned(*static_cast<const uint64*>(Value), EWidth::Eight); return {};
			case ETokenKind::F32: Writer.WriteFloat32Bits(std::bit_cast<uint32>(*static_cast<const float*>(Value))); return {};
			case ETokenKind::F64: Writer.WriteFloat64Bits(std::bit_cast<uint64>(*static_cast<const double*>(Value))); return {};
			case ETokenKind::String:
				Writer.WriteString(*static_cast<const std::string*>(Value)); return {};
			case ETokenKind::Name:
			{
				const FName& Name = *static_cast<const FName*>(Value);
				Writer.WriteName(Name.GetPlainNameView(), Name.GetNumber());
				return {};
			}
			case ETokenKind::Guid:
				Writer.WriteGuid(*static_cast<const FGuid*>(Value)); return {};
			case ETokenKind::Byte:
				Writer.WriteUnsigned(std::to_integer<uint8>(*static_cast<const std::byte*>(Value)), EWidth::One); return {};
			case ETokenKind::Enum:
			{
				const auto* Enum = static_cast<const FEnumProperty*>(Property);
				const uint64 Raw = Enum->GetValueAsUInt64(Container, ArrayIndex);
				switch (Enum->GetUnderlyingType())
				{
				case DurinCodeGen::EEnumUnderlyingType::Int8: Writer.WriteSigned(static_cast<int8>(Raw), EWidth::One); return {};
				case DurinCodeGen::EEnumUnderlyingType::Int16: Writer.WriteSigned(static_cast<int16>(Raw), EWidth::Two); return {};
				case DurinCodeGen::EEnumUnderlyingType::Int32: Writer.WriteSigned(static_cast<int32>(Raw), EWidth::Four); return {};
				case DurinCodeGen::EEnumUnderlyingType::Int64: Writer.WriteSigned(std::bit_cast<int64>(Raw), EWidth::Eight); return {};
				case DurinCodeGen::EEnumUnderlyingType::UInt8: Writer.WriteUnsigned(static_cast<uint8>(Raw), EWidth::One); return {};
				case DurinCodeGen::EEnumUnderlyingType::UInt16: Writer.WriteUnsigned(static_cast<uint16>(Raw), EWidth::Two); return {};
				case DurinCodeGen::EEnumUnderlyingType::UInt32: Writer.WriteUnsigned(static_cast<uint32>(Raw), EWidth::Four); return {};
				case DurinCodeGen::EEnumUnderlyingType::UInt64: Writer.WriteUnsigned(Raw, EWidth::Eight); return {};
				default: return FailCanonicalToken(EReflectedMapKeyError::UnknownEnumStorage, Property, ArrayIndex);
				}
			}
			case ETokenKind::Struct:
			{
				const auto* StructProperty = static_cast<const FStructProperty*>(Property);
				DStruct* Struct = StructProperty->GetStruct();
				if (!SupportsCanonicalFields(Struct))
					return FailCanonicalToken(EReflectedMapKeyError::IncompleteStructEquality, Property, ArrayIndex);
				// Only the key token uses sorted, dense member ordinals. The payload follows Serialize.
				std::vector<std::pair<std::string, FProperty*>> Fields;
				Struct->ForEachProperty([&](FProperty* Field) {
					if (Field && !Field->HasAnyPropertyFlags(EPropertyFlags::Transient))
						Fields.emplace_back(Field->NamePrivate.ToString(), Field);
				}, EPropertyScope::DeclaredOnly);
				std::ranges::sort(Fields, {}, &decltype(Fields)::value_type::first);
				std::expected<void, FReflectedMapKeyError> Result;
				for (uint32 FieldOrdinal = 0; FieldOrdinal < Fields.size() && Result; ++FieldOrdinal)
				{
					auto* Field = Fields[FieldOrdinal].second;
					for (uint32 FieldIndex = 0; FieldIndex < Field->GetArrayDim() && Result; ++FieldIndex)
					{
						Writer.WriteStructField(FieldOrdinal, FieldIndex);
						Result = AppendCanonicalProperty(Field, Value, FieldIndex, Writer);
						if (!Result) Result.error().Route.insert(Result.error().Route.begin(),
							{Property->NamePrivate.ToString(), ArrayIndex});
					}
				}
				return Result;
			}
			default: return FailCanonicalToken(EReflectedMapKeyError::UnsupportedKind, Property, ArrayIndex);
			}
		}
	} // namespace

	auto Private::FCanonicalMapEntries::Collect(const FMapProperty& Map, const void* Container,
		uint32 ArrayIndex, uint64 Count) -> bool
	{
		KeyProperty = Map.GetKeyProp();
		Entries.reserve(Count);
		auto Append = [](void* Context, const void* Key, const void* Value) {
			static_cast<FCanonicalMapEntries*>(Context)->Entries.push_back({Key, Value});
			return true;
		};
		return FConstScriptMapHelper(Map, Map.GetValuePtr(Container, ArrayIndex)).Visit(Append, this) == EContainerOpResult::Success && Entries.size() == Count;
	}

	auto Private::FCanonicalMapEntries::BuildKeys() -> const FCanonicalMapKeys*
	{
		ObjectPackage::FCanonicalMapKeyWriter Writer;
		Keys.Order.reserve(Entries.size());
		for (const auto& Entry : Entries)
		{
			const size_t Offset = Writer.GetBytes().size();
			if (auto Result = AppendCanonicalProperty(KeyProperty, Entry.Key, 0, Writer); !Result)
			{
				Error = std::move(Result.error());
				return nullptr;
			}
			Keys.Order.push_back({Offset, Writer.GetBytes().size() - Offset, Keys.Order.size()});
		}
		Keys.Tokens = Writer.TakeBytes();
		const auto* Data = Keys.Tokens.data();
		std::ranges::sort(Keys.Order, [Data](const auto& A, const auto& B) {
			const int Prefix = std::memcmp(Data + A.Offset, Data + B.Offset, std::min(A.Size, B.Size));
			return Prefix ? Prefix < 0 : A.Size < B.Size;
		});
		return &Keys;
	}

	auto Private::FCanonicalMapEntries::MatchKeys(const FCanonicalMapKeys& Expected) -> const FCanonicalMapKeys*
	{
		if (Entries.size() != Expected.Order.size()) return nullptr;
		// Rebind by ordinal and check the actual key bytes, never a pointer or hash.
		ObjectPackage::FCanonicalMapKeyWriter Scratch;
		for (const auto& Key : Expected.Order)
		{
			Scratch.Reset();
			if (auto Result = AppendCanonicalProperty(KeyProperty, Entries[Key.Index].Key, 0, Scratch); !Result)
			{
				Error = std::move(Result.error());
				return nullptr;
			}
			if (std::ranges::equal(Scratch.GetBytes(), Expected.Token(Key))) continue;

			// A rehash changes ordinals without changing membership. Only this
			// uncommon path needs a second sorted set.
			if (!BuildKeys()) return nullptr;
			for (size_t Index = 0; Index < Entries.size(); ++Index)
				if (!std::ranges::equal(Keys.Token(Keys.Order[Index]), Expected.Token(Expected.Order[Index])))
					return nullptr;
			return &Keys;
		}
		return &Expected;
	}

	auto BuildCanonicalMapKeyToken(
		const FProperty* Property,
		const void* Container,
		uint32 ArrayIndex,
		FByteBuffer& OutToken
	) -> std::expected<void, FReflectedMapKeyError>
	{
		ObjectPackage::FCanonicalMapKeyWriter Writer;
		if (auto Result = AppendCanonicalProperty(Property, Container, ArrayIndex, Writer); !Result) return Result;
		OutToken = Writer.TakeBytes();
		return {};
	}

	auto ValidateCanonicalMapKeyProperty(const FProperty* Property) -> std::expected<void, FReflectedMapKeyError>
	{
		if (!Property) return FailCanonicalToken(EReflectedMapKeyError::NullProperty, Property);
		if (!CanonicalKind(Property->GetKind()))
			return FailCanonicalToken(EReflectedMapKeyError::UnsupportedKind, Property);
		if (const auto* Enum = CastField<FEnumProperty>(Property);
			Enum && Enum->GetUnderlyingType() == DurinCodeGen::EEnumUnderlyingType::Unknown)
			return FailCanonicalToken(EReflectedMapKeyError::UnknownEnumStorage, Property);
		if (const auto* StructField = CastField<FStructProperty>(Property))
		{
			DStruct* Struct = StructField->GetStruct();
			if (!SupportsCanonicalFields(Struct))
					return FailCanonicalToken(EReflectedMapKeyError::IncompleteStructEquality, Property);
				std::expected<void, FReflectedMapKeyError> Result;
				Struct->ForEachProperty([&](FProperty* Field) {
					if (Result && Field && !Field->HasAnyPropertyFlags(EPropertyFlags::Transient))
					{
						Result = ValidateCanonicalMapKeyProperty(Field);
						if (!Result) Result.error().Route.insert(Result.error().Route.begin(),
							{Property->NamePrivate.ToString(), 0});
					}
				}, EPropertyScope::DeclaredOnly);
				return Result;
			}
		return {};
	}

	auto ToString(const FReflectedMapKeyError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case EReflectedMapKeyError::None: return {};
		case EReflectedMapKeyError::NullProperty: return "CanonicalMapKeyInvalidInput: key property is null.";
		case EReflectedMapKeyError::NullContainer:
		case EReflectedMapKeyError::InvalidArrayIndex:
			return "CanonicalMapKeyInvalidInput: property, value, or array index is invalid.";
		case EReflectedMapKeyError::UnsupportedKind:
			return "CanonicalMapKeyUnsupported: object and container keys are not canonicalizable.";
		case EReflectedMapKeyError::UnknownEnumStorage:
			return "CanonicalMapKeyUnsupported: enum underlying type is unknown.";
		case EReflectedMapKeyError::IncompleteStructEquality:
			return "CanonicalMapKeyUnsupported: struct key lacks complete reflected equality semantics.";
		}
		return {};
	}

	auto FArrayProperty::VisitInnerFields(const std::function<void(FProperty*)>& Visitor) const -> void
	{
		Visitor(Inner);
	}

	auto FMapProperty::VisitInnerFields(const std::function<void(FProperty*)>& Visitor) const -> void
	{
		Visitor(KeyProp);
		Visitor(ValueProp);
	}

	auto ForEachNestedProperty(FProperty* Property, const std::function<void(FProperty*)>& Visitor) -> void
	{
		if (!Property) return;
		auto Visit = [&](FProperty* Child) {
			if (!Child) return;
			Visitor(Child);
			ForEachNestedProperty(Child, Visitor);
		};
		if (auto* Struct = GetPropertyStruct(Property))
			Struct->ForEachProperty(Visit, EPropertyScope::DeclaredOnly);
		else Property->VisitInnerFields(Visit);
	}
} // namespace Durin
