#include "Components/CameraComponent.h"
#include "Materials/Material.h"
#include "DObject/MathStructs.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "Materials/MaterialFunction.h"
#include "DObject/Class.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstance.h"
#include "../StaticMesh/DebugTriangle.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Engine/Actor.h"
#include "Engine/LevelStreaming.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "../../../MaterialTestGraph.h"
#include <gtest/gtest.h>

TEST(FMaterialPropertyEditingTests, ArrayReferenceChecksPostProcessDomainBeforePublication)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	Entries.resize(1);
	Tests::FTestEditorTransactorOwner History;
	auto Array = MakePropertyHandle(*Camera.Get(), "PostProcessSettings")->GetChildHandle("WeightedBlendables")->AsArray();
	ASSERT_TRUE(Array);
	auto Object = Array->GetElement(0)->GetChildHandle("Object");
	ASSERT_TRUE(Object);
	EXPECT_EQ(Object->SetValue(FObjectKey(Material.Get())), FPropertyAccess::Fail);
	EXPECT_EQ(Entries.front().Object.Get(), nullptr);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	FMaterialConfiguration Effect{.Domain = EMaterialDomain::PostProcess};
	Effect.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Effect));
	ASSERT_EQ(Object->SetValue(FObjectKey(Material.Get())), FPropertyAccess::Success);
	EXPECT_EQ(Entries.front().Object.Get(), Material.Get());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Entries.front().Object.Get(), nullptr);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Entries.front().Object.Get(), Material.Get());
}

TEST(FMaterialPropertyEditingTests, OwnedParametersShareIdentityAndRejectConflictingNamesAtomically)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Owner(NewObject<DMaterialExpressionScalarParameter>());
	Owner->Id = FGuid::NewGuid(); Owner->Metadata.Id = FGuid::NewGuid();
	Owner->Metadata.Name = "RustAmount"; Owner->DefaultValue = .25f;
	const std::array<DMaterialExpression*, 1> Original{Owner.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Original, {}));
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	const auto Definition = Material->GetParameterDefinitions().front();
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Duplicate(Cast<DMaterialExpressionScalarParameter>(DuplicateObject(Owner.Get(), Durin::GetTransientPackage(), NAME_None).value()));
	Duplicate->Id = FGuid::NewGuid();
	const std::array<DMaterialExpression*, 2> Duplicated{Owner.Get(), Duplicate.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Duplicated, {}));
	Duplicate->Metadata.Id = FGuid::NewGuid(); Duplicate->Metadata.Name = "rustamount";
	EXPECT_FALSE(Material->SetMaterialExpressions(Duplicated, {}));
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Material->GetParameterDefinitions().front(), Definition);
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
	Owner->Metadata.Name = "Weathering";
	ASSERT_TRUE(Material->SetMaterialExpressions(Original, {}));
	EXPECT_EQ(Material->FindParameterDefinition(EMaterialParameterType::Scalar, "Weathering")->Id, Owner->Metadata.Id);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.front()->Id, Owner->Id);
	EXPECT_TRUE(Material->SetParameterValueByInfo({.Name = Owner->Metadata.Name}, FMaterialParameterValue::MakeScalar(.75f)));
	EXPECT_EQ(Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions.front().Get())->DefaultValue, .75f);
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
}

TEST(FMaterialPropertyEditingTests, CustomOverridesRecoverAfterDeclarationRestoration)
{
	auto* Root = Durin::NewObject<Durin::DMaterial>();
	Root->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Parent = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Durin::FMaterialParameterDefinition Definition;
	Definition.Id = Durin::FGuid::NewGuid();
	Definition.Name = "RustAmount";
	Definition.Value.GetScalar() = 0.25f;
	Durin::TStrongObjectPtr<Durin::DMaterialExpressionScalarParameter> Parameter(Durin::NewObject<Durin::DMaterialExpressionScalarParameter>());
	Parameter->Id = Durin::FGuid::NewGuid(); Parameter->Metadata.Id = Definition.Id;
	Parameter->Metadata.Name = Definition.Name; Parameter->DefaultValue = .25f;
	const std::array<Durin::DMaterialExpression*, 1> Original{Parameter.Get()};
	Durin::FMaterialRootInputs Outputs;
	Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Parameter.Get()};
	ASSERT_TRUE(Root->SetMaterialExpressions(Original, Outputs));
	ASSERT_TRUE(Parent->SetParentEditorOnly(Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	ASSERT_TRUE(Parent->SetParameterValueByInfo(Definition.GetParameterInfo(), Durin::FMaterialParameterValue::MakeScalar(0.75f)));
	float Value = 0;
	ASSERT_TRUE(Child->GetScalarParameterValue(Definition.Name, Value));
	EXPECT_EQ(Value, 0.75f);
	Durin::TStrongObjectPtr<Durin::DMaterialExpressionVector4Parameter> Retyped(Durin::NewObject<Durin::DMaterialExpressionVector4Parameter>());
	Retyped->Id = Parameter->Id; Retyped->Metadata = Parameter->Metadata; Retyped->DefaultValue = {.2, .3, .4, 0};
	const std::array<Durin::DMaterialExpression*, 1> Replacement{Retyped.Get()};
	const auto BeforeChildren = Root->GetExpressionCollection().Expressions;
	// A vector owner cannot feed the scalar roughness output.
	EXPECT_FALSE(Root->SetMaterialExpressions(Replacement, Outputs));
	EXPECT_EQ(Root->GetExpressionCollection().Expressions, BeforeChildren);
	ASSERT_TRUE(Root->SetMaterialExpressions(Replacement, {}));
	EXPECT_TRUE(Parent->IsParameterValueOrphanByInfo(Definition.Type, Definition.GetParameterInfo()));
	Durin::FVector3 Vector;
	ASSERT_TRUE(Child->GetVectorParameterValue(Definition.Name, Vector));
	EXPECT_EQ(Vector, Durin::FVector3(.2, .3, .4));
	ASSERT_TRUE(Root->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Parent->IsParameterValueOrphanByInfo(Definition.Type, Definition.GetParameterInfo()));
	ASSERT_TRUE(Root->SetMaterialExpressions(Original, Outputs));
	EXPECT_FALSE(Parent->IsParameterValueOrphanByInfo(Definition.Type, Definition.GetParameterInfo()));
	ASSERT_TRUE(Child->GetScalarParameterValue(Definition.Name, Value));
	EXPECT_EQ(Value, 0.75f);
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::MarkAsGarbage(Root);
}

TEST(FMaterialPropertyEditingTests, CustomDeclarationValidationIsBoundedAndChecksActiveDefaults)
{
	Durin::FMaterialParameterDefinition Definition;
	Definition.Id = Durin::FGuid::NewGuid();
	Definition.Name = "Independent";
	EXPECT_TRUE(Durin::ValidateMaterialParameterDefinitions({}));
	std::vector Definitions{Definition};
	EXPECT_TRUE(Durin::ValidateMaterialParameterDefinitions(Definitions));
	Definitions.front().Type = Durin::EMaterialParameterType::Vector2;
	Definitions.front().Value = Durin::FMaterialParameterValue::MakeVector2({1, 2});
	EXPECT_EQ(Durin::ValidateMaterialParameterDefinitions(Definitions).Error,
		Durin::EMaterialParameterError::InvalidType);
	Definitions.front() = Definition;
	Definitions.front().Value.GetScalar() = std::numeric_limits<float>::infinity();
	EXPECT_EQ(Durin::ValidateMaterialParameterDefinitions(Definitions).Error,
		Durin::EMaterialParameterError::InvalidDefault);
	Definitions.front() = Definition;
	Definitions.push_back(Definition);
	Definitions.back().Id = Durin::FGuid::NewGuid();
	Definitions.back().Name = "independent";
	const auto Duplicate = Durin::ValidateMaterialParameterDefinitions(Definitions);
	EXPECT_EQ(Duplicate.Error, Durin::EMaterialParameterError::DuplicateName);
	EXPECT_EQ(Duplicate.ParameterId, Definitions.back().Id);
	Definitions.assign(Durin::MaterialMaxParameterDefinitionCount + 1, Definition);
	EXPECT_EQ(Durin::ValidateMaterialParameterDefinitions(Definitions).Error,
		Durin::EMaterialParameterError::TooManyDefinitions);
}

TEST(FMaterialPropertyEditingTests, PositionalMaterialOverridesResolveDefaultsAndSurviveMeshSwitches)
{
	Durin::DMaterial* First = Durin::NewObject<Durin::DMaterial>();
	Durin::DMaterial* Second = Durin::NewObject<Durin::DMaterial>();
	Durin::DStaticMesh* Mesh = Durin::Testing::CreateDebugTriangle(nullptr, {"Second"});
	Mesh->SetMaterialSlotDefaultMaterial(0, First);
	Durin::DStaticMeshComponent* Component = Durin::NewObject<Durin::DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);

	EXPECT_EQ(Component->GetNumMaterials(), 2u);
	EXPECT_EQ(Component->GetMaterial(0), First);
	EXPECT_EQ(Component->GetMaterial(1), nullptr);
	EXPECT_FALSE(Component->SetMaterial(9, Second));
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());
	EXPECT_FALSE(Component->SetMaterialByName(Durin::FName("Missing"), Second));
	ASSERT_TRUE(Component->SetMaterialByName(Durin::FName("Second"), Second));
	ASSERT_EQ(Component->GetOverrideMaterials().size(), 2u);
	EXPECT_EQ(Component->GetMaterialOverride(0), nullptr);
	EXPECT_EQ(Component->GetMaterialOverride(1), Second);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	EXPECT_EQ(Component->GetMaterialByName(Durin::FName("Second")), Second);
	EXPECT_EQ(Component->GetMaterialByName(Durin::FName("Missing")), nullptr);
	EXPECT_TRUE(Component->SetMaterial(1, nullptr));
	EXPECT_FALSE(Component->HasMaterialOverride(1));
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());

	ASSERT_TRUE(Component->SetMaterial(0, Second));
	Durin::DStaticMesh* OtherMesh = Durin::Testing::CreateDebugTriangle(nullptr);
	Component->SetStaticMesh(OtherMesh);
	EXPECT_EQ(Component->GetMaterial(0), Second);
	Component->SetStaticMesh(nullptr);
	EXPECT_EQ(Component->GetNumMaterials(), 0u);
	EXPECT_EQ(Component->GetMaterial(0), nullptr);
	Component->SetStaticMesh(Mesh);
	EXPECT_EQ(Component->GetMaterial(0), Second);
	EXPECT_TRUE(Component->ResetMaterial(0));
	EXPECT_EQ(Component->GetMaterial(0), First);
	ASSERT_TRUE(Component->SetMaterial(1, Second));
	Component->SetStaticMesh(OtherMesh);
	EXPECT_EQ(Component->GetNumMaterials(), 1u);
	EXPECT_EQ(Component->GetMaterialOverride(1), Second);
	EXPECT_EQ(Component->GetMaterial(0), nullptr);
	Component->SetStaticMesh(nullptr);
	EXPECT_EQ(Component->GetMaterialOverride(1), Second);
	Component->SetStaticMesh(Mesh);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	auto* Duplicate = Durin::Cast<Durin::DStaticMeshComponent>(
		Durin::DuplicateObject(Component, Durin::GetTransientPackage(), "SparseOverrideDuplicate").value());
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_EQ(Duplicate->GetStaticMesh(), Mesh);
	EXPECT_EQ(Duplicate->GetMaterial(1), Second);
	EXPECT_EQ(Duplicate->GetOverrideMaterials().size(), 2u);
	EXPECT_TRUE(Component->ClearMaterialOverrides());
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());
	EXPECT_FALSE(Component->ClearMaterialOverrides());

	Durin::MarkAsGarbage(Duplicate);
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(OtherMesh);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, StaticMeshComponentValidatesPositionalOverrides)
{
	Durin::DMaterial* Material = Durin::NewObject<Durin::DMaterial>();
	Durin::DStaticMesh* Mesh = Durin::Testing::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Durin::NewObject<Durin::DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(0, Material));
	auto* Overrides = static_cast<Durin::FArrayProperty*>(Component->GetClass()->FindPropertyByName("OverrideMaterials"));
	ASSERT_NE(Overrides, nullptr);
	std::string Error;

	auto* Inner = static_cast<Durin::FObjectProperty*>(Overrides->GetInner());
	ASSERT_NE(Inner, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot InvalidProposal;
	ASSERT_TRUE(Durin::CapturePropertyValue(Overrides, Component, 0, Original));
	Inner->SetObjectPropertyValue(Overrides->GetMutableElementPtr(Component, 0), Mesh);
	ASSERT_TRUE(Durin::CapturePropertyValue(Overrides, Component, 0, InvalidProposal));
	ASSERT_TRUE(Durin::RestorePropertyValue(Overrides, Component, 0, Original));
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, Overrides));
	ASSERT_TRUE(Session);
	const bool EditResult1 = Session->SetValueFromSnapshot(InvalidProposal, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value();
	Error = Session->GetLastError();
	EXPECT_FALSE(EditResult1);
	EXPECT_NE(Error.find("incompatible object at material index 0"), std::string::npos);
	EXPECT_EQ(Component->GetMaterialOverride(0), Material);
	EXPECT_TRUE(Session->CommitInteractiveChange());

	Inner->SetObjectPropertyValue(Overrides->GetMutableElementPtr(Component, 0), Mesh);
	Component->PostLoad();
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());
	EXPECT_EQ(Component->GetMaterialOverride(0), nullptr);
	ASSERT_TRUE(Overrides->Resize(Component, Durin::MaximumMeshMaterialSlots + 1ull));
	Component->PostLoad();
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());
	ASSERT_TRUE(Overrides->Resize(Component, 2));
	Inner->SetObjectPropertyValue(Overrides->GetMutableElementPtr(Component, 0), Material);
	Inner->SetObjectPropertyValue(Overrides->GetMutableElementPtr(Component, 1), nullptr);
	Component->PostLoad();
	EXPECT_EQ(Component->GetOverrideMaterials().size(), 1u);

	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedConstantValueEditPreservesExpressionIdentityAcrossUndoRedo)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Prototype(
		NewObject<DMaterialExpressionScalarConstant>());
	Prototype->Id = FGuid::NewGuid();
	Prototype->Value = 0.25f;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Prototype.Get()};
	const std::array<DMaterialExpression*, 1> Expressions{Prototype.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	auto* Constant = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Constant, nullptr);
	auto* Value = Constant->GetClass()->FindPropertyByName("Value");
	ASSERT_NE(Value, nullptr);
	ASSERT_TRUE(Value->HasAnyPropertyFlags(EPropertyFlags::Edit));
	Tests::FTestEditorTransactorOwner Transactions;
	const auto Target = FPropertyEditTarget::ForMember(Constant, Value);
	const auto Write = [&](float NewValue) {
		return Durin::PropertyEditor::MakePropertyHandle(Target)->SetValue(NewValue) == Durin::PropertyEditor::FPropertyAccess::Success;
	};
	const auto Revision = Material->GetMaterialContentRevision();
	ASSERT_TRUE(Write(0.75f));
	EXPECT_GT(Material->GetMaterialContentRevision(), Revision);
	EXPECT_FLOAT_EQ(Constant->Value, 0.75f);
	EXPECT_FALSE(Write(std::numeric_limits<float>::infinity()));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.front().Get(), Constant);
	EXPECT_FLOAT_EQ(Constant->Value, 0.25f);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.front().Get(), Constant);
	EXPECT_FLOAT_EQ(Constant->Value, 0.75f);
}

TEST(FMaterialPropertyEditingTests, ReflectedPropertyViewTracksMaterialOverrideStructureInSharedHistory)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	const Durin::FName Name("Weight");
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Graph.Parameter(Name)};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	auto* Property = static_cast<Durin::FArrayProperty*>(Instance->GetClass()->FindPropertyByName("ScalarParameterValues"));
	ASSERT_NE(Property, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Instance, 0, Original));
	ASSERT_TRUE(Instance->SetScalarParameterValue(Name, 0.5f));
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Instance, 0, Proposed));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = Name}));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, Property));
	ASSERT_TRUE(Session);
	const bool EditResult2 = Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value();
	Error = Session->GetLastError();
	EXPECT_TRUE(EditResult2);
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_TRUE(Instance->HasLocalParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = Name}));
	EXPECT_TRUE(Error.empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = Name}));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Instance->HasLocalParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = Name}));
	Transactions->Reset();
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedPropertyOverridesValidateAndRestoreIndependentIntent)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_NE(Base, nullptr);
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	auto* Property = Instance->GetClass()->FindPropertyByName("PropertyOverrides");
	ASSERT_NE(Property, nullptr);
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.bOverrideTwoSided = true;
	Overrides.Values.bTwoSided = true;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(CapturePropertyValue(Property, Instance, 0, Proposed));
	ASSERT_TRUE(Instance->SetPropertyOverrides({}));
	Tests::FTestEditorTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Instance, Property));
	ASSERT_TRUE(Session);
	std::string Error;
	const bool EditResult3 = Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value();
	Error = Session->GetLastError();
	EXPECT_TRUE(EditResult3) << Error;
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_EQ(Instance->GetPropertyOverrides(), Overrides);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Instance->GetPropertyOverrides().HasAnyOverride());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Instance->GetPropertyOverrides(), Overrides);
	Transactions->Reset();
	*Property->ContainerPtrToValuePtr<FMaterialPropertyOverrides>(Instance) = Overrides;
	Property->ContainerPtrToValuePtr<FMaterialPropertyOverrides>(Instance)->Values.OpacityMaskThreshold = 2.0f;
	FPropertyValueSnapshot Invalid;
	ASSERT_TRUE(CapturePropertyValue(Property, Instance, 0, Invalid));
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	auto Rejected = Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Instance, Property));
	ASSERT_TRUE(Rejected);
	const bool EditResult4 = Rejected->SetValueFromSnapshot(Invalid, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value();
	Error = Rejected->GetLastError();
	EXPECT_FALSE(EditResult4);
	EXPECT_FALSE(Error.empty());
	EXPECT_TRUE(Rejected->CommitInteractiveChange());
	EXPECT_EQ(Instance->GetPropertyOverrides(), Overrides);
	EXPECT_FALSE(Transactions->CanUndo());
	Transactions->Reset();
	MarkAsGarbage(Instance);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ParentHookRejectsCyclesWithoutCreatingHistory)
{
	auto* First = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Durin::DMaterialInstance* Second = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(First->SetParentEditorOnly(Second));
	Durin::FProperty* ParentProperty = Second->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);

	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Second, 0, Original));
	static_cast<Durin::FObjectProperty*>(ParentProperty)->SetObjectPropertyValue(Second, First);
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Second, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(ParentProperty, Second, 0, Original));

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Second, ParentProperty));
	ASSERT_TRUE(Session);
	std::string Error;
	const bool EditResult5 = Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value();
	Error = Session->GetLastError();
	EXPECT_FALSE(EditResult5);
	EXPECT_EQ(Error, "A material instance cannot create a parent cycle.");
	EXPECT_EQ(Second->GetParent(), nullptr);
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_FALSE(Transactions->CanUndo());

	First->SetParentEditorOnly(nullptr);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ParentTransactionsRestoreInheritedValues)
{
	auto* FirstParent = Durin::NewObject<Durin::DMaterial>();
	auto* SecondParent = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Color = Graph.Parameter<Durin::DMaterialExpressionVector4Parameter>("Tint");
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_BaseColor) = {Color};
	Color->DefaultValue = {.1, .2, .3, 1};
	ASSERT_TRUE(Graph.ApplyTo(*FirstParent));
	Color->DefaultValue = {.7, .6, .5, 1};
	ASSERT_TRUE(Graph.ApplyTo(*SecondParent));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(FirstParent));

	const auto CheckColor = [&](Durin::FVector3f Expected) {
		Durin::FVector3 Color;
		ASSERT_TRUE(Instance->GetVectorParameterValue("Tint", Color));
		EXPECT_EQ(Durin::FVector3f(Color), Expected);
	};
	const Durin::FVector3f FirstColor(0.1f, 0.2f, 0.3f);
	const Durin::FVector3f SecondColor(0.7f, 0.6f, 0.5f);
	CheckColor(FirstColor);

	Durin::FProperty* ParentProperty = Instance->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Instance, 0, Original));
	static_cast<Durin::FObjectProperty*>(ParentProperty)->SetObjectPropertyValue(Instance, SecondParent);
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Instance, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(ParentProperty, Instance, 0, Original));

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto CancelledSession = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, ParentProperty));
	ASSERT_TRUE(CancelledSession);
	ASSERT_TRUE(CancelledSession->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	CheckColor(SecondColor);
	ASSERT_TRUE(CancelledSession->CancelInteractiveChange());
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Instance->GetParent(), FirstParent);
	CheckColor(FirstColor);

	auto CommittedSession = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, ParentProperty));
	ASSERT_TRUE(CommittedSession);
	ASSERT_TRUE(CommittedSession->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	ASSERT_TRUE(CommittedSession->CommitInteractiveChange());
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	CheckColor(SecondColor);

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Instance->GetParent(), FirstParent);
	CheckColor(FirstColor);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	CheckColor(SecondColor);

	ASSERT_TRUE(FirstParent->SetVectorParameterValue(
		"Tint", Durin::FVector3(0.9, 0.1, 0.2)));
	CheckColor(SecondColor);
	ASSERT_TRUE(SecondParent->SetVectorParameterValue(
		"Tint", Durin::FVector3(0.2, 0.8, 0.4)));
	CheckColor({0.2f, 0.8f, 0.4f});
	Transactions->Reset();

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(SecondParent);
	Durin::MarkAsGarbage(FirstParent);
}

TEST(FMaterialPropertyEditingTests, ProductionClassDefaultsMatchFreshOrdinaryObjectGraphs)
{
	(void)Durin::Z_Construct_DStruct_FVector4();
	uint32 ProductionStructCount = 0;
	for (auto* Struct : Durin::GDObjectArray.GetObjectsOfClass<Durin::DStruct>(Durin::EObjectQueryScope::IncludeTemplates))
	{
		if (!Struct->GetQualifiedName().ToString().starts_with("Durin::")) continue;
		++ProductionStructCount;
		EXPECT_EQ(Struct->GetDefaultState(), Durin::EDStructDefaultState::Ready)
			<< Struct->GetQualifiedName().ToString()
			<< " reason=" << static_cast<int>(Struct->GetDefaultReason());
		EXPECT_NE(Struct->GetDefaultValue(), nullptr) << Struct->GetQualifiedName().ToString();
	}
	EXPECT_GT(ProductionStructCount, 0u);

	std::vector<Durin::DClass*> Classes;
	uint32 ProductionClassCount = 0;
	for (auto* Class : Durin::GDObjectArray.GetObjectsOfClass<Durin::DClass>(Durin::EObjectQueryScope::IncludeTemplates))
	{
		const std::string QualifiedName = Class->GetQualifiedName().ToString();
		if (!QualifiedName.starts_with("Durin::")) continue;
		++ProductionClassCount;
		EXPECT_NE(Class->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Uninitialized)
			<< QualifiedName;
		EXPECT_NE(Class->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Constructing)
			<< QualifiedName;
		EXPECT_NE(Class->GetDefaultObjectState(), Durin::EClassDefaultObjectState::Failed)
			<< QualifiedName << " reason=" << static_cast<int>(Class->GetDefaultObjectReason());
		if (Class->GetDefaultObjectState() == Durin::EClassDefaultObjectState::Ready) Classes.push_back(Class);
	}
	EXPECT_GT(ProductionClassCount, 0u);
	EXPECT_FALSE(Classes.empty());
	std::ranges::sort(Classes, [](const Durin::DClass* Left, const Durin::DClass* Right) {
		return Left->GetQualifiedName().ToString() > Right->GetQualifiedName().ToString();
	});

	for (Durin::DClass* Class : Classes)
	{
		const Durin::DObject* DefaultObject = Class->GetDefaultObject();
		ASSERT_NE(DefaultObject, nullptr) << Class->GetQualifiedName().ToString();
		Durin::DObject* Instance = Durin::NewObject(
			Class,
			Durin::GetTransientPackage(),
			Durin::FName(std::format("Parity_{}", Class->GetShortName())));
		ASSERT_NE(Instance, nullptr) << Class->GetQualifiedName().ToString();

		Durin::FDefaultObjectGraphMap DefaultGraph;
		Durin::FDefaultObjectGraphDiagnostic GraphDiagnostic;
		ASSERT_TRUE(DefaultGraph.Build(DefaultObject, Instance, &GraphDiagnostic))
			<< Class->GetQualifiedName().ToString()
			<< " graph_reason=" << static_cast<int>(GraphDiagnostic.Reason)
			<< " path=" << GraphDiagnostic.LogicalPath;
		std::vector<const Durin::DObject*> Templates{DefaultObject};
		for (size_t TemplateIndex = 0; TemplateIndex < Templates.size(); ++TemplateIndex)
		{
			const Durin::DObject* Template = Templates[TemplateIndex];
			const Durin::DObject* Live = DefaultGraph.FindInstance(Template);
			ASSERT_NE(Live, nullptr);
			for (Durin::DObject* Child : Durin::GDObjectArray.GetObjectsWithOuter(
					 Template, Durin::EObjectQueryScope::IncludeTemplates))
			{
				Templates.push_back(Child);
			}
			Template->GetClass()->ForEachProperty([&](Durin::FProperty* Property) {
				if ((Class == Durin::DMaterial::StaticClass() || Class == Durin::DMaterialFunction::StaticClass()
					|| Class == Durin::DMaterialInstanceConstant::StaticClass())
					&& Property->NamePrivate == Durin::FName("EditorOnlyData"))
				{
					// Package-owned editor data is created per asset and restored from its export.
					EXPECT_TRUE(Property->HasAnyPropertyFlags(Durin::EPropertyFlags::AlwaysSerialize));
					const auto* Reference = static_cast<const Durin::FObjectProperty*>(Property);
					EXPECT_EQ(Reference->GetObjectPropertyValue(Template), nullptr);
					const auto* Data = Reference->GetObjectPropertyValue(Live);
					ASSERT_NE(Data, nullptr);
					EXPECT_EQ(Data->GetOuter(), Live);
					return;
				}
				const bool MaterialState = Property->NamePrivate == Durin::FName("StateId")
					&& (Template->IsA(Durin::DMaterial::StaticClass()) || Template->IsA(Durin::DMaterialFunction::StaticClass()));
				const bool StreamingInstance = Property->NamePrivate == Durin::FName("InstanceId")
					&& Template->IsA(Durin::DLevelStreaming::StaticClass());
				const bool ActorIdentity = Property->NamePrivate == Durin::FName("ActorGuid")
					&& Template->IsA(Durin::AActor::StaticClass());
				if (MaterialState || StreamingInstance || ActorIdentity)
				{
					EXPECT_FALSE(Property->ContainerPtrToValuePtr<Durin::FGuid>(Template)->IsValid());
					EXPECT_TRUE(Property->ContainerPtrToValuePtr<Durin::FGuid>(Live)->IsValid());
					return;
				}
				if (Property->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient)
					|| Property->NamePrivate == Durin::FName("CollectionId")
					|| Property->NamePrivate == Durin::FName("VolumetricCloudSceneId")
					|| Property->NamePrivate == Durin::FName("SkyLightSceneId")) return;
				for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
				{
					Durin::FPropertyIdentityDiagnostic IdentityDiagnostic;
					EXPECT_EQ(
						Durin::ComparePropertyValuesWithDefaultGraph(
							Property, Template, Index, Live, Index, DefaultGraph, &IdentityDiagnostic),
						Durin::EPropertyIdentityResult::Identical)
						<< Class->GetQualifiedName().ToString() << ":"
						<< IdentityDiagnostic.PropertyPath << " reason="
						<< static_cast<int>(IdentityDiagnostic.Reason);
				}
			}, Durin::EPropertyScope::IncludeInherited);
		}

		Durin::MarkObjectHierarchyAsGarbage(Instance);
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
