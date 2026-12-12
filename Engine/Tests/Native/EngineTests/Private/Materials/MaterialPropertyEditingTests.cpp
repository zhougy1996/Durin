#include "NativePropertyControlTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialShaderMap.h"
#include "Engine/Actor.h"
#include "Engine/LevelStreaming.h"
#include "DObject/Package.h"
#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "MaterialProgramTestFixture.h"

TEST(FMaterialPropertyEditingTests, OwnedParametersShareIdentityAndRejectConflictingNamesAtomically)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	EXPECT_EQ(Material->FindParameterDefinition("Weathering")->Id, Owner->Metadata.Id);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.front()->Id, Owner->Id);
	EXPECT_TRUE(Material->SetParameterValueByInfo({.Name = Owner->Metadata.Name}, FMaterialParameterValue::MakeScalar(.75f)));
	EXPECT_EQ(Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions.front().Get())->DefaultValue, .75f);
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
}

TEST(FMaterialPropertyEditingTests, CustomDeclarationOverridesRetainOrphansAndRejectRetyping)
{
	InitializeDObjectSystem();
	auto* Root = Durin::NewObject<Durin::DMaterial>();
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
	EXPECT_EQ(CaptureMaterialOutputBindings(*Root), CaptureMaterialOutputBindings(Outputs));
	ASSERT_TRUE(Root->SetMaterialExpressions(Replacement, {}));
	EXPECT_TRUE(Parent->IsParameterValueOrphanByInfo(Definition.GetParameterInfo()));
	Durin::FVector3 Vector;
	ASSERT_TRUE(Child->GetVectorParameterValue(Definition.Name, Vector));
	EXPECT_EQ(Vector, Durin::FVector3(.2, .3, .4));
	ASSERT_TRUE(Root->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(Parent->IsParameterValueOrphanByInfo(Definition.GetParameterInfo()));
	EXPECT_EQ(Parent->GetLocalParameterValueCount(), 1u);
	ASSERT_TRUE(Root->SetMaterialExpressions(Original, Outputs));
	EXPECT_FALSE(Parent->IsParameterValueOrphanByInfo(Definition.GetParameterInfo()));
	ASSERT_TRUE(Child->GetScalarParameterValue(Definition.Name, Value));
	EXPECT_EQ(Value, 0.75f);
	auto* OverridesProperty = Parent->GetClass()->FindPropertyByName("ScalarParameterValues");
	ASSERT_NE(OverridesProperty, nullptr);
	auto* Overrides = OverridesProperty->ContainerPtrToValuePtr<
		std::vector<Durin::FMaterialScalarParameterValue>>(Parent);
	Overrides->clear();
	auto* VectorProperty = Parent->GetClass()->FindPropertyByName("VectorParameterValues");
	ASSERT_NE(VectorProperty, nullptr);
	VectorProperty->ContainerPtrToValuePtr<std::vector<Durin::FMaterialVectorParameterValue>>(Parent)
		->push_back({Definition.Id, Durin::FVector4f(.2f, .3f, .4f, 0.0f)});
	Parent->PostLoad();
	EXPECT_EQ(Parent->GetLocalParameterValueCount(), 1u);
	EXPECT_FALSE(Parent->SetParameterValueByInfo(Definition.GetParameterInfo(), Durin::FMaterialParameterValue::MakeScalar(.5f)));
	EXPECT_EQ(Parent->GetLocalParameterValueCount(), 1u);
	ASSERT_TRUE(Child->GetScalarParameterValue(Definition.Name, Value));
	EXPECT_EQ(Value, 0.25f);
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

TEST(FMaterialPropertyEditingTests, StaticMeshUsesReflectedMaterialSlotSchema)
{
	InitializeDObjectSystem();
	const auto GetMaterialSlotStruct = [](Durin::DClass* MeshClass) {
		auto* Slots = static_cast<Durin::FArrayProperty*>(
			MeshClass->FindPropertyByName("MaterialSlots"));
		if (!Slots || !Slots->GetInner()
			|| Slots->GetInner()->GetKind()
				!= Durin::DurinCodeGen::EPropertyGenFlags::Struct) return static_cast<Durin::DStruct*>(nullptr);
		return static_cast<Durin::FStructProperty*>(Slots->GetInner())->GetStruct();
	};

	Durin::DStruct* StaticSlot = GetMaterialSlotStruct(Durin::DStaticMesh::StaticClass());
	ASSERT_NE(StaticSlot, nullptr);
	EXPECT_EQ(StaticSlot, Durin::FMeshMaterialSlotDefinition::StaticStruct());
	EXPECT_EQ(StaticSlot->GetQualifiedName().ToString(), "Durin::FMeshMaterialSlotDefinition");
	EXPECT_EQ(Durin::MaximumMeshMaterialSlots, 4096u);
}

TEST(FMaterialPropertyEditingTests, StaticPropertiesHaveStableDefaultsAndInstanceInheritance)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Parent = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	const auto* DefaultMaterial = static_cast<const Durin::DMaterial*>(
		Durin::DMaterial::StaticClass()->GetDefaultObject());
	ASSERT_NE(DefaultMaterial, nullptr)
		<< "state=" << static_cast<int>(Durin::DMaterial::StaticClass()->GetDefaultObjectState())
		<< " reason=" << static_cast<int>(Durin::DMaterial::StaticClass()->GetDefaultObjectReason());
	EXPECT_FALSE(DefaultMaterial->GetRenderProxy());
	EXPECT_TRUE(Durin::GetLoadedMaterialDependents(DefaultMaterial).empty());
	EXPECT_TRUE(Base->GetRenderProxy());

	const Durin::FMaterialStaticProperties Defaults;
	EXPECT_EQ(Base->GetStaticProperties(), Defaults);
	EXPECT_EQ(Child->GetStaticProperties(), Defaults);
	const Durin::FMaterialRenderData DefaultRenderData = Durin::Testing::CaptureMaterialRenderData(*Base);

	Durin::FMaterialStaticProperties Properties;
	Properties.BlendMode = Durin::EMaterialBlendMode::Masked;
	Properties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	Properties.bTwoSided = true;
	Properties.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Enabled;
	Properties.OpacityMaskThreshold = 0.4f;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	EXPECT_EQ(Parent->GetStaticProperties(), Properties);
	EXPECT_EQ(Child->GetStaticProperties(), Properties);
	const Durin::FMaterialRenderData BaseRenderData = Durin::Testing::CaptureMaterialRenderData(*Base);
	const Durin::FMaterialRenderData ChildRenderData = Durin::Testing::CaptureMaterialRenderData(*Child);
	EXPECT_NE(BaseRenderData.PlanningPassIdentity, DefaultRenderData.PlanningPassIdentity);
	EXPECT_EQ(ChildRenderData.PlanningPassIdentity, BaseRenderData.PlanningPassIdentity);
	EXPECT_EQ(BaseRenderData.PlanningPassIdentity.ShaderMap.BlendMode, Properties.BlendMode);
	EXPECT_EQ(BaseRenderData.PlanningPassIdentity.ShaderMap.ShadingModel, Properties.ShadingModel);
	EXPECT_FLOAT_EQ(
		BaseRenderData.PlanningPassIdentity.ShaderMap.OpacityMaskThreshold,
		Properties.OpacityMaskThreshold);
	EXPECT_EQ(BaseRenderData.PlanningPassIdentity.bTwoSided, Properties.bTwoSided);
	EXPECT_EQ(
		BaseRenderData.PlanningPassIdentity.DepthWritePolicy,
		Properties.DepthWritePolicy);

	Durin::FMaterialStaticProperties Invalid = Properties;
	Invalid.OpacityMaskThreshold = 1.1f;
	const uint64 InitialVersion = Base->GetRenderChangeCount();
	const auto RejectedProperties = Base->SetStaticProperties(Invalid);
	ASSERT_FALSE(RejectedProperties);
	EXPECT_EQ(RejectedProperties.error(), Durin::ValidateMaterialStaticProperties(Invalid).error());
	EXPECT_EQ(Base->GetStaticProperties(), Properties);
	EXPECT_EQ(Base->GetRenderChangeCount(), InitialVersion);
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	EXPECT_EQ(Base->GetRenderChangeCount(), InitialVersion);
	EXPECT_FALSE(RejectedProperties.error().empty());

	std::expected<void, std::string> Error;
	ASSERT_FALSE((Error = Durin::ValidateMaterialStaticProperties(Invalid)));
	EXPECT_FALSE(Error.error().empty());

	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, BuiltinRecipeHasStableIdentityOrderAndMetadata)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Material = MakeExpandedMaterial("SchemaMaterial");
	const std::span Definitions = Material->GetParameterDefinitions();
	ASSERT_EQ(Definitions.size(), 48u);
	using Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind;
	using Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole;
	const std::array SurfaceOutputs{
		Durin::EMaterialProperty::MP_BaseColor,
		Durin::EMaterialProperty::MP_Normal,
		Durin::EMaterialProperty::MP_Metallic,
		Durin::EMaterialProperty::MP_Roughness,
		Durin::EMaterialProperty::MP_AmbientOcclusion,
		Durin::EMaterialProperty::MP_EmissiveColor,
		Durin::EMaterialProperty::MP_Opacity,
		Durin::EMaterialProperty::MP_OpacityMask,
	};
	std::vector<Durin::FGuid> ExpectedIds;
	for (size_t RoleIndex = 0;
		RoleIndex < Durin::AssetForge::Builtins::MaterialParameters::BuiltinParameterRoleCount;
		++RoleIndex)
	{
		const auto Role = static_cast<EMaterialBuiltinParameterRole>(RoleIndex);
		for (size_t KindIndex = 0;
			KindIndex < Durin::AssetForge::Builtins::MaterialParameters::BuiltinParameterKindCount;
			++KindIndex)
		{
			const auto Kind = static_cast<EMaterialBuiltinParameterKind>(KindIndex);
			const Durin::FGuid Id =
				Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterId(Role, Kind);
			ExpectedIds.push_back(Id);
			EXPECT_EQ(Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(
				SurfaceOutputs[RoleIndex], Kind), Id);
		}
	}
	EXPECT_FALSE(Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(
		static_cast<Durin::EMaterialProperty>(255),
		EMaterialBuiltinParameterKind::Value).IsValid());
	EXPECT_FALSE(Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(
		Durin::EMaterialProperty::MP_BaseColor,
		EMaterialBuiltinParameterKind::Count).IsValid());
	EXPECT_FALSE(Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterId(
		static_cast<EMaterialBuiltinParameterRole>(255),
		EMaterialBuiltinParameterKind::Value).IsValid());
	std::ranges::sort(ExpectedIds);
	std::unordered_set<Durin::FGuid> Ids;
	std::unordered_set<Durin::FName> Names;
	for (size_t Index = 0; Index < Definitions.size(); ++Index)
	{
		const Durin::FMaterialParameterDefinition& Definition = Definitions[Index];
		EXPECT_EQ(Definition.Id, ExpectedIds[Index]);
		EXPECT_TRUE(Ids.insert(Definition.Id).second);
		EXPECT_TRUE(Names.insert(Definition.Name).second);
		EXPECT_FALSE(Definition.Name.IsNone());
		EXPECT_FALSE(Definition.DisplayName.empty());
		const auto& Recipe = Durin::AssetForge::Builtins::GetPBRMaterialParameterDefinitions();
		const auto Expected = std::ranges::find(Recipe, Definition.Id, &Durin::FMaterialParameterDefinition::Id);
		ASSERT_NE(Expected, Recipe.end());
		EXPECT_EQ(Definition, *Expected);
		if (Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(Definition.Id, EMaterialBuiltinParameterKind::UVScale)
			|| Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(Definition.Id, EMaterialBuiltinParameterKind::UVOffset))
		{
			EXPECT_EQ(Definition.Type, Durin::EMaterialParameterType::Vector4);
		}
		switch (Definition.Presentation)
		{
		case Durin::EMaterialParameterPresentation::Drag:
			if (Definition.Type == Durin::EMaterialParameterType::Scalar)
			{
				EXPECT_TRUE(Definition.bHasRange);
				EXPECT_LT(Definition.MinimumValue, Definition.MaximumValue);
			}
			else EXPECT_FALSE(Definition.bHasRange);
			break;
		case Durin::EMaterialParameterPresentation::Integer:
			EXPECT_EQ(Definition.Type, Durin::EMaterialParameterType::Scalar);
			EXPECT_FLOAT_EQ(Definition.MinimumValue, 0.0f);
			EXPECT_FLOAT_EQ(
				Definition.MaximumValue,
				Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(
					Definition.Id,
					Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::UVChannel)
					? 3.0f : 255.0f);
			break;
		case Durin::EMaterialParameterPresentation::Color:
			EXPECT_EQ(Definition.Type, Durin::EMaterialParameterType::Vector4);
			break;
		case Durin::EMaterialParameterPresentation::AssetPicker:
			EXPECT_EQ(Definition.Type, Durin::EMaterialParameterType::Texture);
			break;
		case Durin::EMaterialParameterPresentation::Default: FAIL() << "Built-in parameters require an explicit presentation."; break;
		}
	}
	const auto* Opacity = Material->FindParameterDefinition(
		Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(
			Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole::Opacity).Value);
	EXPECT_NE(Opacity, nullptr);
	EXPECT_EQ(Material->FindParameterDefinition(Durin::FName("oPaCiTy")), Opacity);
	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), 0.5f));
	EXPECT_TRUE(Material->SetVectorParameterValue(
		Durin::FName("BaseColorUVScale"), Durin::FVector3(1.0)));
	EXPECT_TRUE(Material->SetVector2ParameterValue(
		Durin::FName("BaseColorUVScale"), Durin::FVector2(2.0, 3.0)));
	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::FName("UnknownParameter"), 0.5f));
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedPositionalMaterialOverrideUsesSharedTransactions)
{
	FRenderSceneHarness Harness;
	Durin::DMaterial* First = MakeExpandedMaterial("FirstDetailsMaterial");
	Durin::DMaterial* Second = MakeExpandedMaterial("SecondDetailsMaterial");
	ASSERT_TRUE(First->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.2, 0.3)));
	ASSERT_TRUE(Second->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.7, 0.6, 0.5)));
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("DetailsMeshComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(First);
	Component->RegisterComponent();
	const FSceneSnapshot Before = CaptureScene(Harness.Scene);

	Durin::FProperty* OverridesProperty = Component->GetClass()->FindPropertyByName("OverrideMaterials");
	ASSERT_NE(OverridesProperty, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Original));
	ASSERT_TRUE(Component->SetMaterial(0, Second));
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(OverridesProperty, Component, 0, Original));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyControl EditSession;
	ASSERT_TRUE(EditSession.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, OverridesProperty)), true));
	EXPECT_TRUE(Durin::Testing::ApplyControlInput(EditSession, Proposed));
	EXPECT_TRUE(EditSession.Finish(false));
	const FSceneSnapshot After = CaptureScene(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(After.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));
	ASSERT_TRUE(Transactions->Undo());
	const FSceneSnapshot Undone = CaptureScene(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(Undone.Material).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));
	ASSERT_TRUE(Transactions->Redo());
	const FSceneSnapshot Redone = CaptureScene(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(Redone.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));
	Transactions->Reset();

	Component->UnregisterComponent();
	WaitForRenderingThread();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, PositionalMaterialOverridesResolveDefaultsAndSurviveMeshSwitches)
{
	InitializeDObjectSystem();
	Durin::DMaterial* First = MakeExpandedMaterial("FirstReflectedSlotMaterial");
	Durin::DMaterial* Second = MakeExpandedMaterial("SecondReflectedSlotMaterial");
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle(nullptr);
	AddDebugMaterialSlot(Mesh, "Second");
	auto* Slots = static_cast<Durin::FArrayProperty*>(Mesh->GetClass()->FindPropertyByName("MaterialSlots"));
	static_cast<Durin::FMeshMaterialSlotDefinition*>(Slots->GetMutableElementPtr(Mesh, 0))->DefaultMaterial = First;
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
	Durin::DStaticMesh* OtherMesh = Durin::DStaticMesh::CreateDebugTriangle(nullptr);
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
	InitializeDObjectSystem();
	Durin::DMaterial* Material = Durin::NewObject<Durin::DMaterial>();
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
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
	Durin::PropertyEditor::FPropertyControl Session;
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, Overrides)), false));
	const bool EditResult1 = Durin::Testing::ApplyControlInput(Session, InvalidProposal, &Error);
	EXPECT_FALSE(EditResult1);
	EXPECT_NE(Error.find("incompatible object at material index 0"), std::string::npos);
	EXPECT_EQ(Component->GetMaterialOverride(0), Material);
	EXPECT_TRUE(Session.Finish(true));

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

TEST(FMaterialPropertyEditingTests, ReflectedConstantDragSubmitsFinalValueOnceOnRelease)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Prototype(NewObject<DMaterialExpressionScalarConstant>());
	Prototype->Id = FGuid::NewGuid();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Prototype.Get()};
	const std::array<DMaterialExpression*, 1> Expressions{Prototype.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	TStrongObjectPtr<DMaterialInstanceConstant> Dependent(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Dependent->SetParentEditorOnly(Material.Get()));
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Dependent->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(Material->CompileEdits());
	auto& Manager = FAssetCompilingManager::Get();
	Manager.FinishCompilationForObject(*Material);
	Manager.FinishCompilationForObject(*Dependent);
	const auto DependentRequest = Dependent->GetMaterialCompileDebugInfo().RequestId;
	const auto InitialMap = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(InitialMap);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	const auto Before = Material->GetMaterialCompileDebugInfo();
	auto* Constant = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Constant);
	const auto* Value = Constant->GetClass()->FindPropertyByName("Value");
	ASSERT_TRUE(Value);
	PropertyEditor::FPropertyControl Gesture;
	const auto Handle = PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Constant, Value));
	ASSERT_TRUE(Gesture.BeginGesture(Handle, false));
	for (const float Sample : {.3125f, .8125f})
	{
		ASSERT_TRUE(Testing::ApplyControlInput(Gesture, Sample));
		EXPECT_FLOAT_EQ(Constant->Value, Sample);
		Manager.ProcessAsyncTasks();
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Before.RequestId);
		EXPECT_FALSE(Material->GetMaterialCompileStatus().HasScheduledEdits());
		EXPECT_EQ(Material->GetGameThreadShaderMap(), InitialMap);
	}
	ASSERT_TRUE(Gesture.Finish(false));
	ASSERT_EQ(Handle->SetValue(.8125f), PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Dependent->GetMaterialCompileDebugInfo().RequestId, DependentRequest);
	EXPECT_TRUE(Dependent->GetMaterialCompileStatus().HasScheduledEdits());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Before.RequestId + 1);
	EXPECT_FALSE(Material->GetMaterialCompileStatus().HasScheduledEdits());
	Manager.FinishCompilationForObject(*Material);
	const auto FinalMap = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(FinalMap);
	EXPECT_NE(FinalMap->ShaderMapId, InitialMap->ShaderMapId);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().CompiledRevision, Material->GetMaterialContentRevision());
	EXPECT_FLOAT_EQ(Constant->Value, .8125f);
	Manager.FinishCompilationForObject(*Dependent);
}

TEST(FMaterialPropertyEditingTests, ReflectedConstantValueEditPreservesExpressionIdentityAcrossUndoRedo)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	FPropertyView View;
	const auto Target = FPropertyEditTarget::ForMember(Constant, Value);
	const auto Write = [&](float NewValue) {
		return View.SubmitPropertyValueEdit({}, Target, [NewValue](FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<float>(Container, Index) = NewValue;
		}, false);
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

TEST(FMaterialPropertyEditingTests, ReflectedParameterEditCoalescesAndInvalidatesRenderDataAcrossUndoRedo)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Material = MakeExpandedMaterial("TransactionalMaterial");
	const auto Target = MakeMaterialValueTarget(Material, Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole::Opacity).Value, Durin::FName("ScalarValue"));
	ASSERT_TRUE(Target.has_value());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FPropertyView PropertyView;
	std::string Error;
	Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&Error](std::string Message) { Error = std::move(Message); },
	};
	const uint64 BeforeVersion = Material->GetRenderChangeCount();
	EXPECT_TRUE(PropertyView.SubmitPropertyValueEdit(Context, *Target,
		[](Durin::FProperty* ValueProperty, void* Container, uint32 ArrayIndex) {
			*ValueProperty->ContainerPtrToValuePtr<float>(Container, ArrayIndex) = 0.6f;
		}, true));
	EXPECT_TRUE(PropertyView.SubmitPropertyValueEdit(Context, *Target,
		[](Durin::FProperty* ValueProperty, void* Container, uint32 ArrayIndex) {
			*ValueProperty->ContainerPtrToValuePtr<float>(Container, ArrayIndex) = 0.4f;
		}, true));
	EXPECT_GT(Material->GetRenderChangeCount(), BeforeVersion);
	PropertyView.FinishActiveEdit(&Context, false);
	EXPECT_TRUE(Error.empty());
	float Opacity = 0.0f;
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.4f);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
	EXPECT_FLOAT_EQ(Opacity, 1.0f);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.4f);
	Transactions->Reset();
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedPropertyViewTracksPresentedOwnerSeparatelyFromEditTarget)
{
	InitializeDObjectSystem();
	Durin::DMaterialInstance* Owner = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Durin::DMaterial* Material = MakeExpandedMaterial("PropertyViewTarget");
	const auto Target = MakeMaterialValueTarget(Material, Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole::Opacity).Value, Durin::FName("ScalarValue"));
	ASSERT_TRUE(Target.has_value());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FPropertyView PropertyView;
	std::string Error;
	Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&Error](std::string Message) { Error = std::move(Message); },
	};
	PropertyView.HandleOwnerContext(Context, Owner);
	EXPECT_TRUE(PropertyView.SubmitPropertyValueEdit(Context, *Target,
		[](Durin::FProperty* ValueProperty, void* Container, uint32 ArrayIndex) {
			*ValueProperty->ContainerPtrToValuePtr<float>(Container, ArrayIndex) = 0.5f;
		}, true));
	EXPECT_TRUE(std::ranges::any_of(Material->GetExpressionCollection().Expressions,
		[&](const auto& Expression) { return PropertyView.IsEditingObject(Expression.Get()); }));
	PropertyView.HandleOwnerContext(Context, Owner);
	EXPECT_TRUE(PropertyView.IsEditing());

	PropertyView.HandleOwnerContext(Context, Material);
	EXPECT_FALSE(PropertyView.IsEditing());
	EXPECT_TRUE(Error.empty());
	float Opacity = 0.0f;
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.5f);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
	EXPECT_FLOAT_EQ(Opacity, 1.0f);

	Transactions->Reset();
	Durin::MarkAsGarbage(Material);
	Durin::MarkAsGarbage(Owner);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedPropertyViewTracksMaterialOverrideStructureInSharedHistory)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Base = MakeExpandedMaterial("TransactionalOverrideBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	auto* Property = static_cast<Durin::FArrayProperty*>(Instance->GetClass()->FindPropertyByName("ScalarParameterValues"));
	ASSERT_NE(Property, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Instance, 0, Original));
	ASSERT_TRUE(Instance->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.5f));
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Instance, 0, Proposed));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName()}));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	Durin::PropertyEditor::FPropertyControl Session;
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, Property)), true));
	const bool EditResult2 = Durin::Testing::ApplyControlInput(Session, Proposed, &Error);
	EXPECT_TRUE(EditResult2);
	EXPECT_TRUE(Session.Finish(false));
	EXPECT_TRUE(Instance->HasLocalParameterValueByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName()}));
	EXPECT_TRUE(Error.empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName()}));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Instance->HasLocalParameterValueByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName()}));
	Transactions->Reset();
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ReflectedPropertyOverridesValidateAndRestoreIndependentIntent)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Base = MakeExpandedMaterial("ReflectedPropertyBase");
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
	Durin::PropertyEditor::FPropertyControl Session;
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Instance, Property)), true));
	const auto Before = Instance->GetRenderChangeCount();
	std::string Error;
	const bool EditResult3 = Durin::Testing::ApplyControlInput(Session, Proposed, &Error);
	EXPECT_TRUE(EditResult3) << Error;
	EXPECT_TRUE(Session.Finish(false));
	EXPECT_GT(Instance->GetRenderChangeCount(), Before);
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
	Durin::PropertyEditor::FPropertyControl Rejected;
	ASSERT_TRUE(Rejected.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Instance, Property)), true));
	const bool EditResult4 = Durin::Testing::ApplyControlInput(Rejected, Invalid, &Error);
	EXPECT_FALSE(EditResult4);
	EXPECT_FALSE(Error.empty());
	EXPECT_TRUE(Rejected.Finish(true));
	EXPECT_EQ(Instance->GetPropertyOverrides(), Overrides);
	EXPECT_FALSE(Transactions->CanUndo());
	Transactions->Reset();
	MarkAsGarbage(Instance);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, UnknownAndMismatchedSettersDoNotInvalidateRenderState)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Material = Durin::NewObject<Durin::DMaterial>();
	const uint64 Version = Material->GetRenderChangeCount();
	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::FName("UnknownParameter"), 0.25f));
	EXPECT_FALSE(Material->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), 0.25f));
	EXPECT_EQ(Material->GetRenderChangeCount(), Version);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ParentHookRejectsCyclesWithoutCreatingHistory)
{
	InitializeDObjectSystem();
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
	Durin::PropertyEditor::FPropertyControl Session;
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Second, ParentProperty)), true));
	std::string Error;
	const bool EditResult5 = Durin::Testing::ApplyControlInput(Session, Proposed, &Error);
	EXPECT_FALSE(EditResult5);
	EXPECT_EQ(Error, "A material instance cannot create a parent cycle.");
	EXPECT_EQ(Second->GetParent(), nullptr);
	EXPECT_TRUE(Session.Finish(false));
	EXPECT_FALSE(Transactions->CanUndo());

	First->SetParentEditorOnly(nullptr);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ParentTransactionsRenderFromCurrentCanonicalStorage)
{
	FRenderSceneHarness Harness;
	auto* FirstParent = MakeExpandedMaterial("CanonicalFirstParent");
	auto* SecondParent = MakeExpandedMaterial("CanonicalSecondParent");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(FirstParent->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.2, 0.3)));
	ASSERT_TRUE(SecondParent->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.7, 0.6, 0.5)));
	ASSERT_TRUE(Instance->SetParentEditorOnly(FirstParent));

	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("CanonicalParentComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(Instance);
	Component->RegisterComponent();
	const FSceneSnapshot Initial = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Initial.Material).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));

	Durin::FProperty* ParentProperty = Instance->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Instance, 0, Original));
	static_cast<Durin::FObjectProperty*>(ParentProperty)->SetObjectPropertyValue(Instance, SecondParent);
	ASSERT_TRUE(Durin::CapturePropertyValue(ParentProperty, Instance, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(ParentProperty, Instance, 0, Original));

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyControl CancelledSession;
	ASSERT_TRUE(CancelledSession.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, ParentProperty)), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(CancelledSession, Proposed));
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	const FSceneSnapshot Interactive = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Interactive.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));
	ASSERT_TRUE(CancelledSession.Finish(true));
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Instance->GetParent(), FirstParent);
	const FSceneSnapshot Cancelled = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Cancelled.Material).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));

	Durin::PropertyEditor::FPropertyControl CommittedSession;
	ASSERT_TRUE(CommittedSession.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Instance, ParentProperty)), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(CommittedSession, Proposed));
	ASSERT_TRUE(CommittedSession.Finish(false));
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	const FSceneSnapshot Committed = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Committed.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Instance->GetParent(), FirstParent);
	const FSceneSnapshot Undone = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Undone.Material).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Instance->GetParent(), SecondParent);
	const FSceneSnapshot Redone = CaptureScene(Harness.Scene);
	ExpectColorNear(GetMaterialBinding(Redone.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));

	ASSERT_TRUE(FirstParent->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.9, 0.1, 0.2)));
	const FSceneSnapshot PreviousParentChanged = CaptureScene(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(PreviousParentChanged.Material).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));
	ASSERT_TRUE(SecondParent->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.2, 0.8, 0.4)));
	const FSceneSnapshot CurrentParentChanged = CaptureScene(Harness.Scene);

	ExpectColorNear(GetMaterialBinding(CurrentParentChanged.Material).BaseColor, Durin::FVector4f(0.2f, 0.8f, 0.4f, 1.0f));
	Transactions->Reset();

	Component->UnregisterComponent();
	WaitForRenderingThread();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(SecondParent);
	Durin::MarkAsGarbage(FirstParent);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPropertyEditingTests, ProductionClassDefaultsMatchFreshOrdinaryObjectGraphs)
{
	InitializeDObjectSystem();
	(void)Durin::Z_Construct_DStruct_FVector4();
	uint32 ProductionStructCount = 0;
	for (Durin::DObject* Object : Durin::GDObjectArray.GetAll(Durin::EObjectQueryScope::IncludeTemplates))
	{
		auto* Struct = Durin::Cast<Durin::DStruct>(Object);
		if (!Struct || !Struct->GetQualifiedName().ToString().starts_with("Durin::")) continue;
		++ProductionStructCount;
		EXPECT_EQ(Struct->GetDefaultState(), Durin::EDStructDefaultState::Ready)
			<< Struct->GetQualifiedName().ToString()
			<< " reason=" << static_cast<int>(Struct->GetDefaultReason());
		EXPECT_NE(Struct->GetDefaultValue(), nullptr) << Struct->GetQualifiedName().ToString();
	}
	EXPECT_GT(ProductionStructCount, 0u);

	std::vector<Durin::DClass*> Classes;
	uint32 ProductionClassCount = 0;
	for (Durin::DObject* Object : Durin::GDObjectArray.GetAll(Durin::EObjectQueryScope::IncludeTemplates))
	{
		auto* Class = Durin::Cast<Durin::DClass>(Object);
		if (!Class) continue;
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
