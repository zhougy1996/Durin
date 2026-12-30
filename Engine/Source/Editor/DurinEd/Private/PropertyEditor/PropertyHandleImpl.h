#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/ItemPropertyNode.h"

namespace Durin { class FPropertyValueDraft; class FMapProperty; }

namespace Durin::PropertyEditor
{
	auto SupportsMap(const FMapProperty& Map) -> bool;
	auto SupportsPropertyEditing(const FProperty* Property) -> bool;

	// The node owns the address. Only standalone bindings retain their root.
	class FPropertyValueImpl
	{
	public:
		explicit FPropertyValueImpl(FPropertyNodeBinding InBinding) : Binding(std::move(InBinding)) {}
		auto GetEditState() const -> EPropertyEditState;
		template<typename T>
		auto GetValueData(T& OutValue) const -> FPropertyAccess::Result;

	private:
		friend class FPropertyHandleBase;
		FPropertyNodeBinding Binding;
	};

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
		explicit FPropertyHandleBase(FPropertyNodeBinding InBinding);
		~FPropertyHandleBase() override;
		auto CommitInteractiveChange() -> bool override { return EndChange(false); }
		auto CancelInteractiveChange() -> bool override { return EndChange(true); }
		auto SetValueFromCallback(const std::function<void(FProperty*, void*, uint32)>& Assign,
			EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result override;
		static auto CanPublish() -> bool;
		auto GetEditState() const -> EPropertyEditState override;
		auto GetPropertyNode() const -> std::shared_ptr<FItemPropertyNode> { return PropertyValue.Binding.Pin(); }
		auto BindChild(FPropertyEditTarget Target) const -> std::shared_ptr<IPropertyHandle>;
		auto GetStaticArrayElement(uint32 Index) const -> std::shared_ptr<IPropertyHandle>;
		auto GetNodeBindings() const -> std::vector<FPropertyNodeBinding>;
		auto GetChildHandle(FName Name) const -> std::shared_ptr<IPropertyHandle> override;
		auto GetLayoutProperty() const -> FLayoutProperty;
		auto DiffersFromDefault() const -> bool;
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
		struct FInteractiveChange;
		std::unique_ptr<FInteractiveChange> Interaction;
		auto StartChange(bool Transact) -> bool;
		auto EndChange(bool Cancel) -> bool;
		auto RestorePreview(IPropertyHandle& Handle, const FPropertyValueSnapshot& Original) -> std::expected<bool, std::string>;
		auto RunChange(EPropertyValueSetFlags::Type Flags, const std::function<bool()>& Write) -> bool;
		auto PublishSelection(EPropertyValueSetFlags::Type Flags,
			const std::function<std::expected<bool, std::string>(IPropertyHandle&)>& Prepare) -> std::expected<bool, std::string>;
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
		template<typename TWrite>
		auto PublishSingle(EPropertyValueSetFlags::Type Flags, TWrite&& Write, bool bCaptureSnapshot)
			-> std::expected<bool, EPropertyWriteFailure>;
		auto WriteDraft(const FPropertyEditTarget& WriteTarget, FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags,
			FPropertyValueSnapshotPayload& LiveValue) -> std::expected<bool, std::string>;
		auto NotifyValueSet(const FPropertyEditTarget& Target, EPropertyValueSetFlags::Type Flags, bool bChanged) -> void;
	protected:
		auto FinishInteractiveChange() -> void override;
		auto ResolveTarget() const -> FPropertyEditTarget override;
		std::string LastError;

	private:
		template<typename TValue>
		auto ReadValue(TValue& OutValue) const -> FPropertyAccess::Result;
		template<typename TValue>
		auto SetValueWithFlags(const TValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result;
		auto SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result override;
		bool bInteractiveChangeInProgress = false;
		FPropertyValueImpl PropertyValue;
		// A rename follows the writer only. Peers retain the original revision and key.
		std::shared_ptr<FItemPropertyNode> EditedKey;
	};
}
