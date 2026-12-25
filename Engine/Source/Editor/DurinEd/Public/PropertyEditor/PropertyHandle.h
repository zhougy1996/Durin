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

namespace Durin { class DEnum; class FPropertyView; class FPropertyValueDraft; }

namespace Durin::PropertyEditor
{
	namespace FPropertyAccess
	{
		enum Result { MultipleValues, Fail, Success };
	}

	enum class EPropertyWriteFailure { Access, Value };

	struct FPropertyEnumValue
	{
		const DEnum* Type = nullptr;
		uint64 Value = 0;
		auto operator==(const FPropertyEnumValue&) const -> bool = default;
	};

	class IPropertyHandle;

	class IPropertyHandleArray
	{
	public:
		using FResult = std::expected<bool, std::string>;
		using FFlags = EPropertyValueSetFlags::Type;
		virtual ~IPropertyHandleArray() = default;
		virtual auto GetNumElements() const -> std::optional<uint64> = 0;
		virtual auto GetRevision() const -> uint64 = 0;
		virtual auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> = 0;
		virtual auto AddItem(FFlags Flags = 0) -> FResult = 0;
		virtual auto Insert(uint64 Index, FFlags Flags = 0) -> FResult = 0;
		virtual auto DeleteItem(uint64 Index, FFlags Flags = 0) -> FResult = 0;
		virtual auto MoveElementTo(uint64 From, uint64 To, FFlags Flags = 0) -> FResult = 0;
	};

	class IPropertyHandle
	{
	public:
		virtual ~IPropertyHandle() = default;
		DURINED_API auto AsArray() const -> std::shared_ptr<IPropertyHandleArray>;
		virtual auto GetChildHandle(FName Name) const -> std::shared_ptr<IPropertyHandle> = 0;
		// Projected children expose their own metadata but publish through the stored leaf.
		virtual auto GetProperty() const -> const FProperty* { return GetStorageProperty(); }
		auto GetStorageProperty() const -> const FProperty* { return ResolveTarget().LeafProperty; }
		auto GetMemberProperty() const -> const FProperty* { return ResolveTarget().MemberProperty; }
		virtual auto IsEditable() const -> bool = 0;
		auto GetEditState() const -> EPropertyEditState { return ResolveTarget().GetEditState(); }
		DURINED_API virtual auto CanResetToDefault() const -> bool;
		DURINED_API virtual auto ResetToDefault() -> std::expected<bool, std::string>;
		virtual auto GetValue(int32& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(float& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(double& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(bool& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FName& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FPropertyEnumValue& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FObjectKey& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FSoftObjectPath& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FWeakObjectPtr& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector2& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector3& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FVector4& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FLinearColor& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto GetValue(FQuat& OutValue) const -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const int32& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const float& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const double& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const bool& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
		virtual auto SetValue(const FName& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result = 0;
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
		virtual auto GetLastError() const -> const std::string& = 0;
		template<typename T> requires requires { T::StaticStruct(); }
		auto SetValue(const T& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result
		{
			return SetStructValue(T::StaticStruct(), &Value, Flags);
		}

	private:
		friend class FPropertyEditSession;
		friend class FPropertyHandleArray;
		friend class ::Durin::FPropertyView;
		virtual auto SetValueFromDraft(FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags)
			-> std::expected<bool, EPropertyWriteFailure> = 0;
		virtual auto FinishInteractiveChange() -> void = 0;
		virtual auto ResolveTarget() const -> FPropertyEditTarget = 0;
		virtual auto SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result = 0;
	};

	DURINED_API auto MakePropertyHandle(FPropertyEditTarget Target) -> std::shared_ptr<IPropertyHandle>;
	DURINED_API auto MakePropertyHandle(DObject& Object, FName Member, uint32 ArrayIndex = 0) -> std::shared_ptr<IPropertyHandle>;

}
