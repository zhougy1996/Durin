#pragma once

#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "Transactions/Transaction.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using FSoftObjectViewValue = Durin::TSoftObjectPtr<Durin::DObject>;
	using FSoftObjectViewArray = std::vector<FSoftObjectViewValue>;
	using FSoftObjectViewMap = std::unordered_map<std::string, FSoftObjectViewValue>;
	using FWeakObjectViewValue = Durin::TWeakObjectPtr<Durin::DObject>;

	auto GetMutableSoftObjectViewValue(void* Value) -> Durin::FSoftObjectPtr*
	{
		return Value ? &static_cast<FSoftObjectViewValue*>(Value)->GetBase() : nullptr;
	}

	auto GetConstSoftObjectViewValue(const void* Value) -> const Durin::FSoftObjectPtr*
	{
		return Value ? &static_cast<const FSoftObjectViewValue*>(Value)->GetBase() : nullptr;
	}

	auto GetMutableWeakObjectViewValue(void* Value) -> Durin::FWeakObjectPtr*
	{
		return Value ? &static_cast<FWeakObjectViewValue*>(Value)->GetBase() : nullptr;
	}

	auto GetConstWeakObjectViewValue(const void* Value) -> const Durin::FWeakObjectPtr*
	{
		return Value ? &static_cast<const FWeakObjectViewValue*>(Value)->GetBase() : nullptr;
	}

	class DPropertyViewHostTestObject : public Durin::DObject
	{
	public:
		explicit DPropertyViewHostTestObject(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{}

		explicit DPropertyViewHostTestObject(Durin::DClass* Class, Durin::FName Name)
			: DObject(Durin::FObjectInitializer{.Class = Class, .Name = Name})
		{
		}

		static void __DefaultConstructor(const Durin::FObjectInitializer& Initializer)
		{
			new (Initializer.GetObj()) DPropertyViewHostTestObject(Initializer);
		}

		static auto StaticClass() -> Durin::DClass*;

		bool bEditable = true;
		mutable int EditChecks = 0;
		auto SetEditable(bool Value) -> void
		{
			if (std::exchange(bEditable, Value) != Value) Durin::InvalidatePropertyEditState();
		}
		auto CanEditChange(const Durin::FProperty* Property) const -> bool override
		{
			++EditChecks;
			return bEditable && DObject::CanEditChange(Property);
		}

		bool bLockOnProposal = false;
		bool bEraseKeyOnProposal = false;
		auto PreEditChangeProperty(Durin::FPropertyEditProposal& Proposal)
			-> std::expected<void, Durin::FObjectValidationError> override
		{
			if (bLockOnProposal) SetEditable(false);
			if (bEraseKeyOnProposal) SoftMap.erase("Alpha");
			return DObject::PreEditChangeProperty(Proposal);
		}

		void PostEditChangeProperty(const Durin::FPropertyChangedEvent& Event) override
		{
			ChangeTypes.push_back(Event.ChangeType);
		}

		void PostTransacted(const Durin::FTransactionObjectEvent&) override { ++TransactionEvents; }

		int32 TransactionEvents = 0;
		std::vector<Durin::EPropertyChangeType::Type> ChangeTypes;
		int32 Value = 5;
		std::string Text;
		Durin::FVector3f FloatVector{0.0f};
		FSoftObjectViewValue SoftValues[2];
		FWeakObjectViewValue WeakValues[2];
		FSoftObjectViewArray SoftArray;
		FSoftObjectViewMap SoftMap;
	};

	struct FPropertyViewHostTestReflection
	{
		FPropertyViewHostTestReflection()
		{
			Class = new Durin::DClass(
				Durin::EC_StaticConstructor,
				Durin::FName("DPropertyViewHostTestObject"),
				sizeof(DPropertyViewHostTestObject),
				alignof(DPropertyViewHostTestObject),
				Durin::EObjectFlags::Transient,
				Durin::EClassFlags::Native,
				Durin::EClassCastFlags::DClass,
				(Durin::DClass::ClassConstructorType)
					Durin::InternalConstructor<DPropertyViewHostTestObject>
			);
			Class->SetSuperStructBase(Durin::DObject::StaticClass());
			Class->SetTypeNames("DPropertyViewHostTestObject", "", "");
			DPropertyViewHostTestObject OffsetProbe(Class, Durin::FName("OffsetProbe"));
			const auto Offset = static_cast<uint16>(
				reinterpret_cast<const uint8*>(&OffsetProbe.Value)
				- reinterpret_cast<const uint8*>(&OffsetProbe)
			);
			Property = new Durin::FInt32Property(
				Durin::FFieldVariant(Class), Durin::FName("Value"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 1, Offset
			);
			const Durin::FPropertyMetadataParams Metadata{
				.DisplayName = "Bounded Value",
				.ToolTip = "A value with property-edit bounds.",
				.Category = "Numbers",
				.Step = Durin::FPropertyMetadataNumber::FromSigned(1),
				.ClampMin = Durin::FPropertyMetadataNumber::FromSigned(0),
				.ClampMax = Durin::FPropertyMetadataNumber::FromSigned(10),
				.UIMin = Durin::FPropertyMetadataNumber::FromSigned(2),
				.UIMax = Durin::FPropertyMetadataNumber::FromSigned(8),
			};
			Property->ApplyMetadata(Metadata);

			const auto SoftValuesOffset = static_cast<uint16>(
				reinterpret_cast<const uint8*>(&OffsetProbe.SoftValues)
				- reinterpret_cast<const uint8*>(&OffsetProbe));
			SoftProperty = new Durin::FSoftObjectProperty(
				Durin::FFieldVariant(Class), Durin::FName("SoftValues"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 2, SoftValuesOffset, sizeof(FSoftObjectViewValue),
				Durin::DObject::StaticClass(), &GetMutableSoftObjectViewValue, &GetConstSoftObjectViewValue);
			WeakProperty = new Durin::FWeakObjectProperty(
				Durin::FFieldVariant(Class), "WeakValues", Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 2, static_cast<uint16>(reinterpret_cast<const uint8*>(&OffsetProbe.WeakValues)
					- reinterpret_cast<const uint8*>(&OffsetProbe)), sizeof(FWeakObjectViewValue),
				Durin::DObject::StaticClass(), &GetMutableWeakObjectViewValue, &GetConstWeakObjectViewValue);

			ArrayInner = new Durin::FSoftObjectProperty(
				Durin::FFieldVariant(), Durin::FName("SoftArray_Inner"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::None, 1, 0, sizeof(FSoftObjectViewValue),
				Durin::DObject::StaticClass(), &GetMutableSoftObjectViewValue, &GetConstSoftObjectViewValue);
			const auto SoftArrayOffset = static_cast<uint16>(
				reinterpret_cast<const uint8*>(&OffsetProbe.SoftArray)
				- reinterpret_cast<const uint8*>(&OffsetProbe));
			ArrayProperty = new Durin::FArrayProperty(
				Durin::FFieldVariant(Class), Durin::FName("SoftArray"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 1, SoftArrayOffset, sizeof(FSoftObjectViewArray),
				Durin::ResolveArrayBinding<FSoftObjectViewArray>());
			ArrayProperty->SetInner(ArrayInner);

			MapKey = new Durin::FStringProperty(
				Durin::FFieldVariant(), Durin::FName("SoftMap_Key"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::None, 1, 0);
			MapValue = new Durin::FSoftObjectProperty(
				Durin::FFieldVariant(), Durin::FName("SoftMap_Value"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::None, 1, 0, sizeof(FSoftObjectViewValue),
				Durin::DObject::StaticClass(), &GetMutableSoftObjectViewValue, &GetConstSoftObjectViewValue);
			const auto SoftMapOffset = static_cast<uint16>(
				reinterpret_cast<const uint8*>(&OffsetProbe.SoftMap)
				- reinterpret_cast<const uint8*>(&OffsetProbe));
			MapProperty = new Durin::FMapProperty(
				Durin::FFieldVariant(Class), Durin::FName("SoftMap"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 1, SoftMapOffset, sizeof(FSoftObjectViewMap),
				Durin::ResolveMapBinding<FSoftObjectViewMap>());
			MapProperty->SetKeyProp(MapKey);
			MapProperty->SetValueProp(MapValue);

			TextProperty = new Durin::FStringProperty(
				Durin::FFieldVariant(Class), Durin::FName("Text"), Durin::EObjectFlags::Transient,
				Durin::EPropertyFlags::Edit, 1, static_cast<uint16>(reinterpret_cast<const uint8*>(&OffsetProbe.Text)
					- reinterpret_cast<const uint8*>(&OffsetProbe)));
			Property->SetNext(TextProperty);
			TextProperty->SetNext(SoftProperty);
			SoftProperty->SetNext(ArrayProperty);
			ArrayProperty->SetNext(MapProperty);
			MapProperty->SetNext(WeakProperty);
			Class->SetChildProperties(Property);
			require(Class->Link());
			Class->Register(Durin::DClass::StaticClass, "", "DPropertyViewHostTestObject");
			Durin::DObjectForceRegistration(Class);
		}

		Durin::DClass* Class = nullptr;
		Durin::FProperty* TextProperty = nullptr;
		Durin::FProperty* Property = nullptr;
		Durin::FSoftObjectProperty* SoftProperty = nullptr;
		Durin::FWeakObjectProperty* WeakProperty = nullptr;
		Durin::FArrayProperty* ArrayProperty = nullptr;
		Durin::FSoftObjectProperty* ArrayInner = nullptr;
		Durin::FMapProperty* MapProperty = nullptr;
		Durin::FProperty* MapKey = nullptr;
		Durin::FSoftObjectProperty* MapValue = nullptr;
	};

	auto GetPropertyViewHostTestReflection() -> FPropertyViewHostTestReflection&
	{
		static FPropertyViewHostTestReflection Reflection;
		return Reflection;
	}

	auto DPropertyViewHostTestObject::StaticClass() -> Durin::DClass*
	{
		return GetPropertyViewHostTestReflection().Class;
	}

	auto EnsureSoftObjectPropertyViewMount() -> void
	{
		static const bool bInitialized = []() {
			const std::filesystem::path Root =
				Durin::Testing::CreateTestFixtureDirectory("SoftObjectPropertyView");
			Durin::Testing::RegisterMountPointForTests(
				"/SoftObjectPropertyView/", Root.generic_string() + "/");
			return true;
		}();
		(void)bInitialized;
	}

	auto MakeSoftObjectPropertyViewPath(std::string_view Name) -> Durin::FSoftObjectPath
	{
		EnsureSoftObjectPropertyViewMount();
		Durin::FSoftObjectPath Path;
		EXPECT_TRUE(Durin::FSoftObjectPath::TryCreate(
			std::format("/SoftObjectPropertyView/{}.{}", Name, Name), Path));
		return Path;
	}
}
