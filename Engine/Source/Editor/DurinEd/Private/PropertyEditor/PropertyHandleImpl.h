#pragma once

#include "PropertyEditor/PropertyHandle.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin { class FPropertyValueDraft; class FMapProperty; }

namespace Durin::PropertyEditor
{
	struct FRotationCache;
	auto SupportsMap(const FMapProperty& Map) -> bool;

	// Resolves a reflected member or nested path on the bound object generation.
	class FPropertyHandleBase : public IPropertyHandle
	{
	public:
		struct FLayoutProperty
		{
			DObject* Object = nullptr;
			FProperty* Property = nullptr;
			std::optional<uint32> ArrayIndex;
		};

		static auto Combine(std::vector<std::shared_ptr<IPropertyHandle>> Handles) -> std::shared_ptr<IPropertyHandle>;
		auto GetProperty() const -> const FProperty* override
		{ return PerObject.empty() ? GetStorageProperty() : PerObject.front()->GetProperty(); }
		FPropertyHandleBase(DObject& Object, FName Member, std::optional<uint32> ArrayIndex);
		explicit FPropertyHandleBase(FPropertyEditTarget Target);
		auto GetChildHandle(FName Name) const -> std::shared_ptr<IPropertyHandle> override;
		auto GetLayoutProperty() const -> FLayoutProperty;
		auto SetValueFromSnapshot(const FPropertyValueSnapshot& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags)
			-> std::expected<bool, EPropertyWriteFailure> override;
		auto GetLastError() const -> const std::string& override { return LastError; }
		auto IsEditable() const -> bool override;
		auto GetValue(int8& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(int16& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(int32& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(int64& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(uint8& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(uint16& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(uint32& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(uint64& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(float& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(double& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(bool& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FName& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(std::string& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FPropertyEnumValue& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FObjectKey& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FSoftObjectPath& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FWeakObjectPtr& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FVector2& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FVector3& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FVector4& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FLinearColor& OutValue) const -> FPropertyAccess::Result override;
		auto GetValue(FQuat& OutValue) const -> FPropertyAccess::Result override;
		auto SetValue(const int8& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const int16& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const int32& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const int64& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const uint8& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const uint16& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const uint32& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const uint64& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const float& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const double& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const bool& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FName& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const std::string& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FPropertyEnumValue& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FObjectKey& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FSoftObjectPath& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FWeakObjectPtr& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FVector2& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FVector3& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FVector4& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FLinearColor& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;
		auto SetValue(const FQuat& Value, EPropertyValueSetFlags::Type Flags = EPropertyValueSetFlags::DefaultFlags) -> FPropertyAccess::Result override;

	private:
		auto ResetToDefault() -> std::expected<bool, std::string> override;
		friend class FPropertyEditSession;
		template<typename, typename> friend class FPropertyHandleContainer;
		struct FPendingWrite
		{
			FPropertyValueSnapshotPayload Before, Normalized;
			std::optional<FPropertyValueSnapshot> RenamedKey;
			bool PreserveOmitted = false;
			bool Changed = false;
		};
		FPendingWrite* Pending = nullptr;
		auto FollowRename(const FPropertyValueSnapshot& Key) -> void;
		auto WriteSelection(EPropertyValueSetFlags::Type Flags,
			const std::function<std::expected<bool, std::string>(IPropertyHandle&)>& Prepare) -> std::expected<bool, std::string>;
		auto ApplyNormalized(const FPropertyEditTarget& Target, const FPropertyValueSnapshotPayload& Normalized,
			bool PreserveOmitted, FPropertyValueSnapshotPayload& LiveValue) -> std::expected<bool, std::string>;
		auto SetValueFromDraft(FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags)
			-> std::expected<bool, EPropertyWriteFailure> override;
		template<typename TWrite>
		auto PublishValue(EPropertyValueSetFlags::Type Flags, TWrite&& Write, bool bCaptureSnapshot = true)
			-> std::expected<bool, EPropertyWriteFailure>;
		auto WriteDraft(const FPropertyEditTarget& WriteTarget, FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags,
			FPropertyValueSnapshotPayload& LiveValue) -> std::expected<bool, std::string>;
		auto NotifyValueSet(const FPropertyEditTarget& Target, EPropertyValueSetFlags::Type Flags, bool bChanged) -> void;
	protected:
		auto FinishInteractiveChange() -> void override;
		auto ResolveTarget() const -> FPropertyEditTarget override;
		std::string LastError;

	private:
		auto ResolveMember(DObject*& OutOwner) const -> const FProperty*;
		template<typename TValue>
		auto ReadValue(TValue& OutValue) const -> FPropertyAccess::Result;
		template<typename TValue>
		auto SetValueWithFlags(const TValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result;
		auto SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result override;
		bool bInteractiveChangeInProgress = false;
		mutable std::shared_ptr<FRotationCache> RotationCache;

		TWeakObjectPtr<DObject> Object;
		FName Member;
		std::optional<uint32> ArrayIndex;
		std::optional<FPropertyEditTarget> PathTarget;
	};
}
