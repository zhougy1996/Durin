#pragma once

#include "CoreMinimal.h"

#include "DObject/StrongObjectPtr.h"
#include "DObject/AssetPath.h"
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Math/Color.h"
#include "Math/Vector.h"
#include "PropertyEditor/PropertyEditing.h"
#include "Transactions/Transaction.h"

namespace Durin { class DEnum; class FPropertyValueDraft; }

namespace Durin::PropertyEditor
{
	namespace FPropertyAccess
	{
		enum Result { MultipleValues, Fail, Success };
	}

	// Only Success exposes a common value. An adapter may still carry presentation
	// data for MultipleValues (for example the storage type of a numeric field).
	template<typename T>
	struct TPropertyRead
	{
		FPropertyAccess::Result Access = FPropertyAccess::Fail;
		T Value{};

		auto IsAvailable() const -> bool { return Access != FPropertyAccess::Fail; }
		auto IsMixed() const -> bool { return Access == FPropertyAccess::MultipleValues; }
		auto Common() const -> std::optional<T>
		{
			if (Access == FPropertyAccess::Success) return Value;
			return {};
		}
	};

	enum class EPropertyWriteFailure { Access, Value };

	struct FPropertyEnumValue
	{
		const DEnum* Type = nullptr;
		uint64 Value = 0;
		auto operator==(const FPropertyEnumValue&) const -> bool = default;
	};

	class IPropertyHandle;

	// An available collection can have different lengths across its owners.
	struct FCollectionSize
	{
		uint64 Minimum, Maximum;
		auto IsMixed() const -> bool { return Minimum != Maximum; }
		auto operator==(const FCollectionSize&) const -> bool = default;
	};

	class IPropertyHandleCollection
	{
	public:
		using FResult = std::expected<bool, std::string>;
		using FFlags = EPropertyValueSetFlags::Type;
		virtual ~IPropertyHandleCollection() = default;
		virtual auto GetSize() const -> std::optional<FCollectionSize> = 0;
		auto GetNumElements() const -> std::optional<uint64>
		{
			if (auto Size = GetSize(); Size && !Size->IsMixed()) return Size->Minimum;
			return {};
		}
		virtual auto GetRevision() const -> uint64 = 0;
		virtual auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> = 0;
	};

	class IResizablePropertyHandleCollection : public IPropertyHandleCollection
	{
	public:
		virtual auto AddItem(FFlags Flags = 0) -> FResult = 0;
		virtual auto DeleteItem(uint64 Index, FFlags Flags = 0) -> FResult = 0;
	};

	class IPropertyHandleMap : public IResizablePropertyHandleCollection
	{
	public:
		virtual auto AddItem(const FPropertyValueSnapshot& Key, const FPropertyValueSnapshot& Value, FFlags Flags = 0) -> FResult = 0;
		using IResizablePropertyHandleCollection::AddItem;
		virtual auto DeleteEntry(const FPropertyValueSnapshot& Key, FFlags Flags = 0) -> FResult = 0;
	};

	class IPropertyHandleArray : public IResizablePropertyHandleCollection
	{
	public:
		virtual auto EmptyArray(FFlags Flags = 0) -> FResult = 0;
		virtual auto Insert(uint64 Index, FFlags Flags = 0) -> FResult = 0;
		virtual auto MoveElementTo(uint64 From, uint64 To, FFlags Flags = 0) -> FResult = 0;
	};

	class IPropertyHandle
	{
	public:
		virtual ~IPropertyHandle() = default;
		DURINED_API auto AsMap() const -> std::shared_ptr<IPropertyHandleMap>;
		DURINED_API auto GetKeyHandle() const -> std::shared_ptr<IPropertyHandle>;
		DURINED_API auto IsMapKey() const -> bool;
		// Fixed children are enumerated in display order. Their paths carry the physical index.
		DURINED_API auto AsFixedArray() const -> std::shared_ptr<IPropertyHandleCollection>;
		DURINED_API auto GetIndexInArray() const -> std::optional<uint64>;
		DURINED_API auto AsArray() const -> std::shared_ptr<IPropertyHandleArray>;
		virtual auto GetChildHandle(FName Name) const -> std::shared_ptr<IPropertyHandle> = 0;
		// Projected children expose their own metadata but publish through the stored leaf.
		virtual auto GetProperty() const -> const FProperty* { return GetStorageProperty(); }
		// Intrinsic vector axes take their numeric settings from the enclosing vector.
		DURINED_API auto GetNumericMetadataProperty() const -> const FProperty*;
		auto GetStorageProperty() const -> const FProperty* { return ResolveTarget().LeafProperty; }
		auto GetMemberProperty() const -> const FProperty* { return ResolveTarget().MemberProperty; }
		virtual auto IsEditable() const -> bool = 0;
		virtual auto GetEditState() const -> EPropertyEditState = 0;
		auto GetNumPerObjectValues() const -> size_t { return PerObject.empty() ? 1 : PerObject.size(); }
		// A sample supplies the type for an indeterminate widget, never the displayed value.
		auto GetFirstHandle() const -> const IPropertyHandle& { return PerObject.empty() ? *this : *PerObject.front(); }
		DURINED_API virtual auto CanResetToDefault() const -> bool;
		DURINED_API virtual auto ResetToDefault() -> std::expected<bool, std::string>;
		template<typename T>
		auto Read() const -> TPropertyRead<T>
		{
			TPropertyRead<T> State;
			State.Access = GetValue(State.Value);
			return State;
		}

		virtual auto GetValue(int8& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(int16& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(int32& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(int64& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(uint8& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(uint16& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(uint32& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(uint64& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(float& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(double& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(bool& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FName& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(std::string& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FPropertyEnumValue& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FObjectKey& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FSoftObjectPath& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FWeakObjectPtr& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector2& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector3& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector4& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FLinearColor& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FQuat& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const int8& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const int16& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const int32& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const int64& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const uint8& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const uint16& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const uint32& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const uint64& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const float& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const double& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const bool& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FName& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const std::string& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FPropertyEnumValue& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FObjectKey& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FSoftObjectPath& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FWeakObjectPtr& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FVector2& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FVector3& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FVector4& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FLinearColor& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FQuat& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValueFromSnapshot(const FPropertyValueSnapshot& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags)
			-> std::expected<bool, EPropertyWriteFailure> = 0;
		// InteractiveChange starts on the first write. A final ordinary write also commits.
		virtual auto CommitInteractiveChange() -> bool = 0;
		virtual auto CancelInteractiveChange() -> bool = 0;
		virtual auto SetValueFromCallback(const std::function<void(FProperty*, void*, uint32)>& Assign,
			EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto GetLastError() const -> const std::string& = 0;
		template<typename T> requires requires { T::StaticStruct(); }
		auto SetValue(const T& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result
		{
			return SetStructValue(T::StaticStruct(), &Value, Flags);
		}

	protected:
		std::vector<std::shared_ptr<IPropertyHandle>> PerObject;

	private:
		friend class FPropertyHandleBase;
		friend class FFixedArrayHandle;
		template<typename, typename> friend class FPropertyHandleContainer;
		virtual auto SetValueFromDraft(FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags)
			-> std::expected<bool, EPropertyWriteFailure> = 0;
		virtual auto FinishInteractiveChange() -> void = 0;
		virtual auto ResolveTarget() const -> FPropertyEditTarget = 0;
		virtual auto SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result = 0;
	};

	DURINED_API auto MakePropertyHandle(std::span<DObject* const> Objects, FName Member, std::optional<uint32> ArrayIndex = {})
		-> std::shared_ptr<IPropertyHandle>;
	DURINED_API auto MakePropertyHandle(FPropertyEditTarget Target) -> std::shared_ptr<IPropertyHandle>;
	DURINED_API auto MakePropertyHandle(DObject& Object, FName Member, std::optional<uint32> ArrayIndex = {}) -> std::shared_ptr<IPropertyHandle>;

}
