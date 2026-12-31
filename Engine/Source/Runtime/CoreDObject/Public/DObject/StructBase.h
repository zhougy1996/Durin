#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "DObject/ScriptExposure.h"

namespace Durin
{
	class FField;
	class FProperty;
	namespace Private { class FGCReferenceSchema; class FGCReferenceSchemaRegistry; struct FGCReferenceBuilder; }

	enum class EPropertyScope : uint8
	{
		DeclaredOnly,
		IncludeInherited,
	};

	// Provides the common object identity for all reflected runtime metadata.
	class DType : public DObject
	{
		FScriptExposure ScriptExposure;
		bool bScriptExposureSet = false;
	public:
		DECLARE_CLASS_INTRINSIC_API(DType, DObject, COREDOBJECT_API)
        auto GetScriptExposure() const -> const FScriptExposure& { return ScriptExposure; }
        auto SetScriptExposure(FScriptExposure Value) -> void
        {
            require(Value.Validate());
            require(!bScriptExposureSet || ScriptExposure == Value);
            ScriptExposure = std::move(Value); bScriptExposureSet = true;
        }

		DType(EStaticConstructor, EObjectFlags InFlags)
			: DObject(EC_StaticConstructor, InFlags)
		{
		}
	};

	// Describes reflected fields and memory layout shared by classes and value structs.
	class DStructBase : public DType
	{
	public:
		DECLARE_CLASS_INTRINSIC_API(DStructBase, DType, COREDOBJECT_API)

		DStructBase(EStaticConstructor, uint32 InSize, uint32 InMinAlignment, EObjectFlags InFlags)
			: DType(EC_StaticConstructor, InFlags)
			, PropertiesSize(InSize)
			, MinAlignment(InMinAlignment)
		{
		}

	private:
		FField* ChildProperties = nullptr;
		enum class EPropertyLinkState : uint8 { Mutable, Linking, Linked };
		EPropertyLinkState PropertyLinkState = EPropertyLinkState::Mutable;

		uint32 PropertiesSize = 0;

		uint32 MinAlignment = 0;

		DStructBase* SuperStructBase = nullptr;
		std::shared_ptr<const Private::FGCReferenceSchema> ReferenceSchema;
		std::vector<std::shared_ptr<const FProperty>> OwnedProperties;

		friend class Private::FGCReferenceSchemaRegistry;
		friend struct Private::FGCReferenceBuilder;
		auto ValidateInheritedPropertyNames() const -> void;
		auto ValidateSerializedPropertyNames() const -> void;

		// Functions compile a parameter schema instead of an object member schema.
		friend class DFunction;
		auto SealProperties() -> void;

	public:
		// Seals field configuration. Class dispatch admission is a separate step.
		COREDOBJECT_API virtual auto Link() -> bool;
		auto ArePropertiesLinked() const -> bool { return PropertyLinkState == EPropertyLinkState::Linked; }
		COREDOBJECT_API auto CheckPropertiesMutable() const -> void;
		auto GetChildProperties() const -> FField* { return ChildProperties; }
		auto SetStructureLayout(uint32 Size, uint32 Alignment) -> void
		{ CheckPropertiesMutable(); PropertiesSize = Size; MinAlignment = Alignment; }
		// Borrowed chains are for native metadata whose caller owns field lifetime.
		COREDOBJECT_API auto SetChildProperties(FField* Properties) -> void;
		COREDOBJECT_API auto AddCppProperty(FProperty* Property) -> void;
		COREDOBJECT_API auto AddOwnedProperty(std::shared_ptr<const FProperty> Property) -> FProperty*;

		auto SetSuperStructBase(DStructBase* InSuperStructBase) -> void
		{
			CheckPropertiesMutable();
			SuperStructBase = InSuperStructBase;
		}

		auto GetSuperStructBase() const -> DStructBase* { return SuperStructBase; }
		auto GetStructureSize() const -> uint32 { return PropertiesSize; }
		auto GetMinAlignment() const -> uint32 { return MinAlignment; }

		COREDOBJECT_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void override;

		// Visits in declaration order within each type, starting with the oldest included base.
		COREDOBJECT_API auto ForEachProperty(const std::function<void(FProperty*)>& Visitor,
			EPropertyScope Scope = EPropertyScope::IncludeInherited) const -> void;

		COREDOBJECT_API auto FindPropertyByName(FName InName,
			EPropertyScope Scope = EPropertyScope::IncludeInherited) const -> FProperty*;
		// Resolves a serialized field name through current names and owner-scoped legacy aliases.
		COREDOBJECT_API auto FindPropertyBySerializedName(
			FName InName, EPropertyScope Scope = EPropertyScope::IncludeInherited) const -> FProperty*;
	};

}
