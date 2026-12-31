#pragma once

#include "CoreMinimal.h"
#include "EditorTransactionTestSupport.h"

#include "PropertyEditor/PropertyEditing.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"

#include "DObject/DurinPropertyTypes.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/AssetPath.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectPtr.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SplineComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstance.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using FTestTransactorOwner = Durin::Tests::FTestEditorTransactorOwner;

	struct FValueContainer
	{
		int32 Value = 0;
	};

	struct FGuidValueContainer
	{
		Durin::FGuid Value;
	};

	struct FObjectValueContainer
	{
		Durin::TObjectPtr<Durin::DObject> Value;
	};

	struct FArrayValueContainer
	{
		std::vector<int32> Values;
	};

	struct FMapValueContainer
	{
		std::unordered_map<std::string, int32> Values;
	};

	struct FCapturedChange
	{
		Durin::EPropertyChangeType::Type ChangeType = Durin::EPropertyChangeType::ValueSet;
		Durin::EPropertyChangeOrigin Origin = Durin::EPropertyChangeOrigin::Edit;
		const Durin::FProperty* MemberProperty = nullptr;
		const Durin::FProperty* LeafProperty = nullptr;
		std::vector<Durin::EPropertyPathSelector> Selectors;
		std::vector<uint64> Indices;
		Durin::FByteBuffer MapKeyData;
	};

	class DEditObserver : public Durin::DObject
	{
	public:
		explicit DEditObserver(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DObject(Initializer)
		{}

		auto PreEditChangeProperty(Durin::FPropertyEditProposal& Proposal) -> std::expected<void, Durin::FObjectValidationError> override
		{
			++PreChangeCount;
			LastProposalFlags = Proposal.Flags;
			return PreChange ? PreChange(Proposal) : std::expected<void, Durin::FObjectValidationError>{};
		}

		auto PostEditChangeProperty(const Durin::FPropertyChangedEvent& Event) -> void override
		{
			FCapturedChange& Change = Changes.emplace_back();
			Change.ChangeType = Event.ChangeType;
			Change.Origin = Event.Origin;
			Change.MemberProperty = Event.MemberProperty;
			Change.LeafProperty = Event.LeafProperty;
			for (const Durin::FPropertyPathSegment& Segment : Event.Path)
			{
				Change.Selectors.push_back(Segment.Selector);
				Change.Indices.push_back(Segment.Index);
				if (!Segment.MapKeyData.empty()) Change.MapKeyData.assign(Segment.MapKeyData.begin(), Segment.MapKeyData.end());
			}
		}

		// Observe replay completion separately from the per-property event stream.
		auto PreEditUndo() -> void override
		{
			++PreUndoCount;
			if (PreUndo) PreUndo();
		}

		auto PostEditUndo() -> void override
		{
			++PostUndoCount;
			if (PostUndo) PostUndo();
		}

		uint32 PreUndoCount = 0;
		uint32 PostUndoCount = 0;
		std::function<void()> PreUndo;
		std::function<void()> PostUndo;
		std::vector<FCapturedChange> Changes;
		std::function<std::expected<void, Durin::FObjectValidationError>(Durin::FPropertyEditProposal&)> PreChange;
		uint32 PreChangeCount = 0;
		Durin::PropertyEditor::EPropertyValueSetFlags::Type LastProposalFlags = Durin::PropertyEditor::EPropertyValueSetFlags::DefaultFlags;
	};

	class DReflectedTransactionTestObject final : public DEditObserver
	{
	public:
		explicit DReflectedTransactionTestObject(
			const Durin::FObjectInitializer& Initializer = Durin::FObjectInitializer::Get())
			: DEditObserver(Initializer)
		{ SetFlags(Durin::EObjectFlags::Transactional); }

		static void __DefaultConstructor(const Durin::FObjectInitializer& Initializer)
		{
			new (Initializer.GetObj()) DReflectedTransactionTestObject(Initializer);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			static Durin::DClass* Class = nullptr;
			if (Class) return Class;
			Class = new Durin::DClass(
				Durin::EC_StaticConstructor, Durin::FName("Tests::DReflectedTransactionTestObject"),
				sizeof(DReflectedTransactionTestObject), alignof(DReflectedTransactionTestObject),
				Durin::EObjectFlags::NoFlags, Durin::EClassFlags::None,
				Durin::EClassCastFlags::DClass,
				(Durin::DClass::ClassConstructorType)
					Durin::InternalConstructor<DReflectedTransactionTestObject>);
			Class->SetSuperStructBase(Durin::DObject::StaticClass());
			Class->SetTypeNames("DReflectedTransactionTestObject", "", "");

			auto* ValueProperty = new Durin::FInt32Property(
				Durin::FFieldVariant(Class), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::Edit, 1,
				STRUCT_OFFSET_UINT16(DReflectedTransactionTestObject, Value));
			auto* GuidProperty = new Durin::FGuidProperty(
				Durin::FFieldVariant(Class), Durin::FName("GuidValue"), Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::Edit, 1,
				STRUCT_OFFSET_UINT16(DReflectedTransactionTestObject, GuidValue));
			auto* ObjectProperty = new Durin::FObjectProperty(
				Durin::FFieldVariant(Class), Durin::FName("ObjectValue"), Durin::EObjectFlags::NoFlags,
				Durin::EPropertyFlags::Edit, 1,
				STRUCT_OFFSET_UINT16(DReflectedTransactionTestObject, ObjectValue),
				sizeof(Durin::TObjectPtr<Durin::DObject>),
				Durin::DObject::StaticClass(), true,
				[](const void* ValueAddress) -> Durin::DObject* {
					return static_cast<const Durin::TObjectPtr<Durin::DObject>*>(ValueAddress)->Get();
				},
				[](void* ValueAddress, Durin::DObject* Object) {
					*static_cast<Durin::TObjectPtr<Durin::DObject>*>(ValueAddress) = Object;
				});
			ValueProperty->SetNext(GuidProperty);
			GuidProperty->SetNext(ObjectProperty);
			Class->SetChildProperties(ValueProperty);
			require(Class->Link());
			Class->Register(Durin::DClass::StaticClass, "", "DReflectedTransactionTestObject");
			Durin::DObjectForceRegistration(Class);
			return Class;
		}

		static auto FindProperty(std::string_view Name) -> Durin::FProperty*
		{
			return StaticClass()->FindPropertyByName(Durin::FName(Name));
		}

		int32 Value = 0;
		Durin::FGuid GuidValue;
		Durin::TObjectPtr<Durin::DObject> ObjectValue;
	};

	class FManagedEditObserver
	{
	private:
		DReflectedTransactionTestObject* ManagedObject = nullptr;
		Durin::TStrongObjectPtr<Durin::DObject> StrongObject;

	public:
		FManagedEditObserver()
			: ManagedObject(Durin::NewObject<DReflectedTransactionTestObject>())
			, StrongObject(ManagedObject)
			, Changes(ManagedObject->Changes)
			, PreChange(ManagedObject->PreChange)
		{
		}

		operator DEditObserver&() const { return *ManagedObject; }
		auto Get() const -> DEditObserver* { return ManagedObject; }

		std::vector<FCapturedChange>& Changes;
		std::function<std::expected<void, Durin::FObjectValidationError>(Durin::FPropertyEditProposal&)>& PreChange;
	};

	auto MakeValueProperty() -> std::unique_ptr<Durin::FProperty>
	{
		auto Property = std::make_unique<Durin::FInt32Property>(
			Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::Edit, 1, static_cast<uint16>(offsetof(FValueContainer, Value))
		);
		return Property;
	}

	auto MakeGuidProperty() -> std::unique_ptr<Durin::FProperty>
	{
		auto Property = std::make_unique<Durin::FGuidProperty>(
			Durin::FFieldVariant(), Durin::FName("Value"), Durin::EObjectFlags::NoFlags,
			Durin::EPropertyFlags::Edit, 1, static_cast<uint16>(offsetof(FGuidValueContainer, Value))
		);
		return Property;
	}

	using FStringIntMap = std::unordered_map<std::string, int32>;

	auto MakeArrayProperty(Durin::FProperty& Inner) -> std::unique_ptr<Durin::FArrayProperty>
	{
		auto Property = std::make_unique<Durin::FArrayProperty>(
			Durin::FFieldVariant(), Durin::FName("Values"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::Edit,
			1, static_cast<uint16>(offsetof(FArrayValueContainer, Values)), static_cast<uint16>(sizeof(std::vector<int32>)),
			Durin::ResolveArrayBinding<std::vector<int32>>()
		);
		Property->SetInner(&Inner);
		return Property;
	}

	auto MakeMapProperty(Durin::FProperty& Key, Durin::FProperty& Value) -> std::unique_ptr<Durin::FMapProperty>
	{
		auto Property = std::make_unique<Durin::FMapProperty>(
			Durin::FFieldVariant(), Durin::FName("Values"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::Edit,
			1, static_cast<uint16>(offsetof(FMapValueContainer, Values)), static_cast<uint16>(sizeof(FStringIntMap)), Durin::ResolveMapBinding<FStringIntMap>()
		);
		Property->SetKeyProp(&Key);
		Property->SetValueProp(&Value);
		return Property;
	}

	auto CaptureValue(const Durin::FProperty* Property, FValueContainer& Container, int32 Value) -> Durin::FPropertyValueSnapshot
	{
		FValueContainer Proposed{Value};
		Durin::FPropertyValueSnapshot Snapshot;
		EXPECT_TRUE(Durin::CapturePropertyValue(Property, &Proposed, 0, Snapshot));
		return Snapshot;
	}

	auto MakeTarget(DEditObserver& Object, const Durin::FProperty* Property, FValueContainer& Container) -> Durin::FPropertyEditTarget
	{
		Durin::FPropertyEditTarget Target;
		Target.Object = &Object;
		Target.MemberProperty = Property;
		Target.LeafProperty = Property;
		Target.SnapshotProperty = Property;
		Target.SnapshotContainer = &Container;
		Target.Path.push_back({Property});
		return Target;
	}

	auto MakeReflectedRevisionTestPackage() -> Durin::DPackage*
	{
		Durin::Testing::FScopedMountRegistryFixture MountFixture;
		Durin::Testing::RegisterMountPointForTests(
			"/ReflectedRevisionTests/",
			(Durin::Testing::GetTestWorkDirectory() / "ReflectedRevisionTests").generic_string() + "/"
		);
		static uint64 NextPackageId = 1;
		const std::string Name = "Package" + std::to_string(NextPackageId++);
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate("/ReflectedRevisionTests/" + Name, Path));
		Durin::DPackage* Package = Durin::CreatePackage(Path);
		return Package;
	}
}
