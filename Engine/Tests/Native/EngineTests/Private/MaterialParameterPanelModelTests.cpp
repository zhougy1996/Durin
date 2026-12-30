#include "../../MaterialTestGraph.h"
#include "DObject/Class.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Texture/Texture.h"
#include "DObject/Package.h"
#include "Graph/MaterialEditingOperations.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/TypedMaterialGraphTestFixture.h"
#include "MaterialGraphOperations.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "AssetRegistry/Scan.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "Asset/PackageReload.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/PackageSerialization.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "Texture/Texture2D.h"
#include "Widgets/MaterialParameterPanelModel.h"

#include <gtest/gtest.h>

namespace
{
	using FPropertyTransactionHarness = Durin::Tests::FTestEditorTransactorOwner;

	auto FindEntry(
		const Durin::MaterialEditor::FMaterialParameterPanelModel& Model,
		const Durin::FGuid& ParameterId
	) -> const Durin::MaterialEditor::FMaterialParameterPanelEntry*
	{
		const auto& Entries = Model.GetEntries();
		const auto It = std::ranges::find(Entries, ParameterId, &Durin::MaterialEditor::FMaterialParameterPanelEntry::ParameterId);
		return It == Entries.end() ? nullptr : &*It;
	}

	auto AddOpacity(Durin::Testing::FMaterialTestGraph& Graph) -> Durin::FGuid
	{
		auto* Opacity = Graph.Parameter("Opacity");
		Opacity->DefaultValue = 1.f;
		Graph.Outputs.Get(Durin::EMaterialProperty::MP_Opacity) = {Opacity};
		return Opacity->Metadata.Id;
	}
}

TEST(FMaterialParameterPanelModelTests, IntegerPresentationCanonicalizesSubmittedValues)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Channel = Graph.Parameter("Channel");
	Channel->Metadata.Presentation = Durin::EMaterialParameterPresentation::Integer;
	Channel->bHasRange = true;
	Channel->MinimumValue = 0;
	Channel->MaximumValue = 3;
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Channel};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Material = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Material->SetParentEditorOnly(Base));
	ASSERT_TRUE(Material->SetScalarParameterValue(Durin::FName("Channel"), 0));
	FPropertyTransactionHarness Transactions;
	std::string Error;
	auto Report = [&](std::string Message) { Error = std::move(Message); };
	const Durin::MaterialEditor::FMaterialParameterPanelModel Model(Material);
	const auto* UVChannel = FindEntry(Model, Channel->Metadata.Id);
	ASSERT_NE(UVChannel, nullptr);

	auto Value = UVChannel->Value;
	Value.GetScalar() = 2.6f;
	ASSERT_TRUE(Model.SubmitValueEdit(Report, *UVChannel, Value));
	float StoredValue = 0.0f;
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::FName("Channel"), StoredValue));
	EXPECT_FLOAT_EQ(StoredValue, 3.0f);

	Value.GetScalar() = -10.0f;
	ASSERT_TRUE(Model.SubmitValueEdit(Report, *UVChannel, Value));
	ASSERT_TRUE(Material->GetScalarParameterValue(Durin::FName("Channel"), StoredValue));
	EXPECT_FLOAT_EQ(StoredValue, 0.0f);
	EXPECT_TRUE(Error.empty());

	Transactions->Reset();
	Durin::MarkAsGarbage(Material);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, ResetAndOrphanRemovalAreTransactional)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	const auto Id = AddOpacity(Graph);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Base->SetScalarParameterValue("Opacity", 0.65f));
	ASSERT_TRUE(Instance->SetScalarParameterValue("Opacity", 0.3f));

	FPropertyTransactionHarness Transactions;
	std::string Error;
	auto Report = [&](std::string Message) { Error = std::move(Message); };
	Durin::MaterialEditor::FMaterialParameterPanelModel OverrideModel(Instance);
	const auto* Opacity = FindEntry(OverrideModel, Id);
	ASSERT_NE(Opacity, nullptr);
	const auto ExpectOpacity = [&](float Value, const Durin::DMaterialInterface* Source) {
		OverrideModel.Refresh();
		const auto* Row = FindEntry(OverrideModel, Id);
		ASSERT_NE(Row, nullptr);
		EXPECT_EQ(Row->Source, Source);
		EXPECT_FLOAT_EQ(Row->Value.GetScalar(), Value);
	};
	ASSERT_TRUE(OverrideModel.SetOverrideEnabled(Report, *Opacity, false));
	ExpectOpacity(0.65f, Base);
	ASSERT_TRUE(Transactions->Undo());
	ExpectOpacity(0.3f, Instance);
	ASSERT_TRUE(Transactions->Redo());
	ExpectOpacity(0.65f, Base);

	ASSERT_TRUE(Instance->SetScalarParameterValue("Opacity", 0.3f));
	ASSERT_TRUE(Instance->SetParentEditorOnly(nullptr));
	Durin::MaterialEditor::FMaterialParameterPanelModel OrphanModel(Instance);
	ASSERT_EQ(OrphanModel.GetEntries().size(), 1u);
	const auto& Orphan = OrphanModel.GetEntries().front();
	EXPECT_TRUE(Orphan.bOrphan);
	EXPECT_EQ(Orphan.ParameterId, Id);
	ASSERT_TRUE(OrphanModel.RemoveOrphan(Report, Orphan));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo(Durin::EMaterialParameterType::Scalar, {.Name = "Opacity"}));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Error.empty());

	Transactions->Reset();
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, BaseAndTexturePickerValuesUseSharedUndoHistory)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	const auto Id = AddOpacity(Graph);
	auto* Sample = Graph.Parameter<Durin::DMaterialExpressionTextureSampleParameter2D>("Texture");
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	FPropertyTransactionHarness Transactions;
	std::string Error;
	auto Report = [&](std::string Message) { Error = std::move(Message); };

	Durin::MaterialEditor::FMaterialParameterPanelModel BaseModel(Base);
	const auto* BaseOpacity = FindEntry(BaseModel, Id);
	ASSERT_NE(BaseOpacity, nullptr);
	ASSERT_TRUE(Durin::MaterialEditor::MaterialEditing::SetParameterDefault(*Base, BaseOpacity->ParameterId, .7f));
	float Opacity = 0.0f;
	ASSERT_TRUE(Base->GetScalarParameterValue("Opacity", Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.7f);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Base->GetScalarParameterValue("Opacity", Opacity));
	EXPECT_FLOAT_EQ(Opacity, 1.0f);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Base->GetScalarParameterValue("Opacity", Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.7f);

	Durin::MaterialEditor::FMaterialParameterPanelModel InheritedModel(Instance);
	const auto* InheritedTexture = FindEntry(InheritedModel, Sample->Metadata.Id);
	ASSERT_NE(InheritedTexture, nullptr);
	ASSERT_TRUE(InheritedModel.SetOverrideEnabled(Report, *InheritedTexture, true));
	Durin::MaterialEditor::FMaterialParameterPanelModel TextureModel(Instance);
	const auto* TextureEntry = FindEntry(TextureModel, Sample->Metadata.Id);
	ASSERT_NE(TextureEntry, nullptr);
	auto TextureValue = TextureEntry->Value;
	TextureValue.GetTexture().Texture = Texture;
	TextureValue.GetTexture().SamplerSource = Durin::ESamplerSourceMode::SharedClamp;
	TextureValue.GetTexture().TextureFallback = Durin::EMaterialTextureFallback::Black;
	ASSERT_TRUE(TextureModel.SubmitValueEdit(Report, *TextureEntry, TextureValue));
	Durin::DTexture* ResolvedTexture = nullptr;
	ASSERT_TRUE(Instance->GetTextureParameterValue(
		"Texture", ResolvedTexture));
	EXPECT_EQ(ResolvedTexture, Texture);
	Durin::FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Texture, TextureEntry->ParameterInfo, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, TextureValue.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, Durin::EMaterialTextureFallback::Black);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Instance->GetTextureParameterValue(
		"Texture", ResolvedTexture));
	EXPECT_EQ(ResolvedTexture, nullptr);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Texture, TextureEntry->ParameterInfo, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Durin::ESamplerSourceMode::FromTextureAsset);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, Durin::EMaterialTextureFallback::White);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Instance->GetTextureParameterValue(
		"Texture", ResolvedTexture));
	EXPECT_EQ(ResolvedTexture, Texture);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Texture, TextureEntry->ParameterInfo, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, TextureValue.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, Durin::EMaterialTextureFallback::Black);

	Transactions->Reset();
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::MarkAsGarbage(Texture);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, SwitchingOverrideCommitsEachParameterSeparately)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	const auto Alpha = AddOpacity(Graph);
	auto* Roughness = Graph.Parameter("Roughness");
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Roughness};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	FPropertyTransactionHarness Transactions;
	std::string Error;
	auto Report = [&](std::string Message) { Error = std::move(Message); };
	const auto Beta = Roughness->Metadata.Id;
	FMaterialParameterPanelModel Model(Instance.Get());
	ASSERT_TRUE(Model.SetOverrideEnabled(Report, *FindEntry(Model, Alpha), true));
	ASSERT_TRUE(Model.SetOverrideEnabled(Report, *FindEntry(Model, Beta), true));
	Model.Refresh();
	Transactions->Reset();
	const auto Read = [&](const FGuid& Id) {
		FMaterialParameterValue Value;
		EXPECT_TRUE(Instance->GetLocalParameterValueByInfo(FindEntry(Model, Id)->Value.GetType(), FindEntry(Model, Id)->ParameterInfo, Value));
		return Value;
	};
	const auto BeforeAlpha = Read(Alpha), BeforeBeta = Read(Beta);
	const auto Edited = FMaterialParameterValue::MakeScalar(.123f);
	ASSERT_TRUE(Model.SubmitValueEdit(Report, *FindEntry(Model, Alpha), Edited)) << Error;
	ASSERT_TRUE(Model.SubmitValueEdit(Report, *FindEntry(Model, Beta), Edited));
	EXPECT_EQ(Read(Alpha), Edited);
	EXPECT_EQ(Read(Beta), Edited);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Read(Alpha), Edited);
	EXPECT_EQ(Read(Beta), BeforeBeta);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Read(Alpha), BeforeAlpha);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Read(Alpha), Edited);
	EXPECT_EQ(Read(Beta), Edited);
}

TEST(FMaterialParameterPanelModelTests, RowsFollowParentOverridesAndGraphChanges)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* OtherBase = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	const auto Id = AddOpacity(Graph);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Graph.ApplyTo(*OtherBase));
	auto* Parent = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	Durin::MaterialEditor::FMaterialParameterPanelModel Model(Child);
	ASSERT_TRUE(Parent->SetScalarParameterValue("Opacity", 0.4f));
	EXPECT_TRUE(Model.NeedsRefresh());
	Model.Refresh();
	ASSERT_NE(FindEntry(Model, Id), nullptr);
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 0.4f);
	EXPECT_EQ(FindEntry(Model, Id)->Source, Parent);
	ASSERT_TRUE(Child->SetScalarParameterValue("Opacity", 0.2f));
	Model.Refresh();
	EXPECT_TRUE(FindEntry(Model, Id)->bHasLocalOverride);
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 0.2f);

	ASSERT_TRUE(Base->SetMaterialExpressions({}, {}));
	Model.Refresh();
	ASSERT_EQ(Model.GetEntries().size(), 1u);
	EXPECT_TRUE(Model.GetEntries().front().bOrphan);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	Model.Refresh();
	EXPECT_FALSE(FindEntry(Model, Id)->bOrphan);
	ASSERT_TRUE(Parent->SetParentEditorOnly(OtherBase));
	Model.Refresh();
	ASSERT_NE(FindEntry(Model, Id), nullptr);
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 0.2f);
	ASSERT_TRUE(Parent->SetParentEditorOnly(nullptr));
	Model.Refresh();
	ASSERT_EQ(Model.GetEntries().size(), 1u);
	EXPECT_TRUE(Model.GetEntries().front().bOrphan);

	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::MarkAsGarbage(Base);
	Durin::MarkAsGarbage(OtherBase);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, ReflectedDefaultEditsUpdateInheritedValuesAndUndo)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Scalar = Graph.Parameter("Roughness");
	Scalar->DefaultValue = 1.f;
	const auto Id = Scalar->Metadata.Id;
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Scalar};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	Durin::MaterialEditor::FMaterialParameterPanelModel BaseModel(Base);
	Durin::MaterialEditor::FMaterialParameterPanelModel Model(Instance);
	FPropertyTransactionHarness Transactions;
	ASSERT_NE(FindEntry(BaseModel, Id), nullptr);
	auto* Owned = Base->GetExpressionInputForProperty(Durin::EMaterialProperty::MP_Roughness)->Expression.Get();
	ASSERT_NE(Owned, nullptr);
	auto EditedHandle = Durin::PropertyEditor::MakePropertyHandle(*Owned, "DefaultValue");
	ASSERT_TRUE(EditedHandle->SetValue(0.35f, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	Model.Refresh();
	BaseModel.Refresh();
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 0.35f);
	EXPECT_FLOAT_EQ(FindEntry(BaseModel, Id)->Definition->Value.GetScalar(), 0.35f);
	ASSERT_TRUE(EditedHandle->CommitInteractiveChange());
	ASSERT_TRUE(Transactions->Undo());
	Model.Refresh();
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 1.0f);
	Transactions->Reset();
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, RootPanelIncludesUnreachableCustomDefaults)
{
	auto* Material = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Tint = Graph.Parameter<Durin::DMaterialExpressionVector4Parameter>("UnusedTint");
	Tint->DefaultValue = {1, 2, 3, 4};
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	const Durin::MaterialEditor::FMaterialParameterPanelModel Model(Material);
	ASSERT_EQ(Model.GetEntries().size(), 1u);
	const auto& Entry = Model.GetEntries().front();
	EXPECT_EQ(Entry.ParameterId, Tint->Metadata.Id);
	EXPECT_EQ(Entry.Control, Durin::MaterialEditor::EMaterialParameterControlKind::Vector);
	EXPECT_EQ(Entry.Value.GetVector4(), Durin::FVector4(1, 2, 3, 4));
	EXPECT_FALSE(Entry.bOrphan);
	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialParameterPanelModelTests, TypedResourceOutputsSkipUnusedUVDependencies)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto UV = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	UV->Metadata.Id = FGuid::NewGuid(); UV->Metadata.Name = "OnlySampleUV";
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Metadata.Id = FGuid::NewGuid(); Sample->Metadata.Name = "SharedTexture";
	Sample->TextureUsage = ETextureUsage::Normal;
	auto Mask = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>();
	Mask->Input = {UV.Get()}; Mask->SetChannels({true, true, false, false});
	Sample->UV = {Mask.Get()};
	auto ResourceConsumer = Testing::MakeGraphExpression<DMaterialExpressionTextureSample2D>();
	ResourceConsumer->Texture = {Sample.Get(), 7};
	const std::array<DMaterialExpression*, 4> Expressions{UV.Get(), Mask.Get(), Sample.Get(), ResourceConsumer.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_OpacityMask) = {ResourceConsumer.Get(), 5};
	ASSERT_TRUE(Base->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	MaterialEditor::FMaterialParameterPanelModel Model(Instance.Get());
	EXPECT_NE(FindEntry(Model, Sample->Metadata.Id), nullptr);
	EXPECT_EQ(FindEntry(Model, UV->Metadata.Id), nullptr);
	Outputs.Get(EMaterialProperty::MP_Normal) = {Sample.Get(), 1};
	ASSERT_TRUE(Base->SetMaterialExpressions(Expressions, Outputs));
	Model.Refresh();
	EXPECT_NE(FindEntry(Model, UV->Metadata.Id), nullptr);
	Outputs.Get(EMaterialProperty::MP_Normal).Connection = {};
	ASSERT_TRUE(Base->SetMaterialExpressions(Expressions, Outputs));
	Model.Refresh();
	EXPECT_EQ(FindEntry(Model, UV->Metadata.Id), nullptr);
	EXPECT_NE(FindEntry(Model, Sample->Metadata.Id), nullptr);
}

TEST(FMaterialParameterPanelModelTests, ParameterRowsTrackTransitiveFunctionEdits)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	TStrongObjectPtr<DMaterialInstanceConstant> Sibling(NewObject<DMaterialInstanceConstant>());
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto A = FGuid::NewGuid(), B = FGuid::NewGuid();
	const auto X = FGuid::NewGuid(), Y = FGuid::NewGuid();
	auto InputA = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	InputA->Port = {.Id = A, .Type = EMaterialProgramValueType::Float, .Name = "A"};
	auto InputB = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	InputB->Port = {.Id = B, .Type = EMaterialProgramValueType::Float, .Name = "B"};
	auto OutputX = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	OutputX->Port = {.Id = X, .Type = EMaterialProgramValueType::Float, .Name = "X"};
	auto OutputY = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	OutputY->Port = {.Id = Y, .Type = EMaterialProgramValueType::Float, .Name = "Y"};
	OutputX->Source = {InputA.Get()}; OutputY->Source = {InputB.Get()};
	const std::array<DMaterialExpression*, 4> Body{InputA.Get(), InputB.Get(), OutputX.Get(), OutputY.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	auto Nested = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	const auto Connect = [A, B](DMaterialExpressionFunctionCall& Call, DMaterialFunction& Target,
		DMaterialExpression* First, DMaterialExpression* Second) {
		ASSERT_TRUE(Call.SetMaterialFunction(&Target));
		const auto FirstSlot = Call.FindInputBindingIndex(A);
		const auto SecondSlot = Call.FindInputBindingIndex(B);
		ASSERT_GE(FirstSlot, 0);
		ASSERT_GE(SecondSlot, 0);
		Call.FunctionInputs[FirstSlot].Input = {First};
		Call.FunctionInputs[SecondSlot].Input = {Second};
	};
	ASSERT_NO_FATAL_FAILURE(Connect(*Nested, *Function, InputA.Get(), InputB.Get()));
	OutputX->Source = {Nested.Get(), 0, X}; OutputY->Source = {Nested.Get(), 0, Y};
	const std::array<DMaterialExpression*, 5> WrapperBody{InputA.Get(), InputB.Get(), OutputX.Get(), OutputY.Get(), Nested.Get()};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(WrapperBody));
	auto ParameterA = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	ParameterA->Metadata.Id = FGuid::NewGuid(); ParameterA->Metadata.Name = "ParameterA";
	auto ParameterB = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	ParameterB->Metadata.Id = FGuid::NewGuid(); ParameterB->Metadata.Name = "ParameterB";
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_NO_FATAL_FAILURE(Connect(*Call, *Wrapper, ParameterA.Get(), ParameterB.Get()));
	const std::array<DMaterialExpression*, 3> Expressions{ParameterA.Get(), ParameterB.Get(), Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get(), 0, X};
	ASSERT_TRUE(Base->SetMaterialExpressions(Expressions, Outputs));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	ASSERT_TRUE(Sibling->SetParentEditorOnly(Base.Get()));
	const auto Initial = Instance->GetAuthoredParameterReachability();
	ASSERT_TRUE(Initial->Validation);
	MaterialEditor::FMaterialParameterPanelModel Model(Instance.Get());
	EXPECT_NE(FindEntry(Model, ParameterA->Metadata.Id), nullptr);
	EXPECT_EQ(FindEntry(Model, ParameterB->Metadata.Id), nullptr);
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = ParameterA->Metadata.Name}, FMaterialParameterValue::MakeScalar(0.4f)));
	const auto Unreachable = Instance->SetParameterValueByInfo({.Name = ParameterB->Metadata.Name}, FMaterialParameterValue::MakeScalar(0.4f));
	ASSERT_FALSE(Unreachable);
	EXPECT_NE(Unreachable.error().find(ParameterB->Metadata.Id.ToString()), std::string::npos);
	Model.Refresh();

	// Only the nested function changes; neither the root nor wrapper revision advances.
	OutputX->Source = {InputB.Get()}; OutputY->Source = {InputA.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const auto Changed = Instance->GetAuthoredParameterReachability();
	ASSERT_TRUE(Changed->Validation);
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo(Durin::EMaterialParameterType::Scalar, {.Name = ParameterA->Metadata.Name}));
	EXPECT_TRUE(Model.NeedsRefresh());
	Model.Refresh();
	ASSERT_NE(FindEntry(Model, ParameterA->Metadata.Id), nullptr);
	EXPECT_TRUE(FindEntry(Model, ParameterA->Metadata.Id)->bOrphan);
	EXPECT_NE(FindEntry(Model, ParameterB->Metadata.Id), nullptr);

	auto Internal = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Internal->Metadata = {.Id = FGuid::NewGuid(), .Name = "Internal", .GroupName = "Controls"};
	OutputX->Source = {Internal.Get()};
	const std::array<DMaterialExpression*, 5> Mixed{InputA.Get(), InputB.Get(), Internal.Get(), OutputX.Get(), OutputY.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Mixed));
	Model.Refresh();
	const auto* Row = FindEntry(Model, Internal->Metadata.Id);
	ASSERT_TRUE(Row && Row->Definition);
	EXPECT_EQ(Row->Definition->GroupName, FName("Controls"));
	EXPECT_EQ(Row->DeclarationPath, Function->GetObjectPath());
	EXPECT_EQ(Row->Source, Base.Get());
	OutputX->Source = {InputB.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));

	// Removing a used output disconnects the wrapper. Recreating the port requires an explicit reconnection.
	OutputX->Port.Id = FGuid::NewGuid();
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	const auto Failed = Instance->GetAuthoredParameterReachability();
	EXPECT_FALSE(Failed->Validation);
	EXPECT_FALSE(Failed->Validation.Diagnostics.empty());
	OutputX->Port.Id = X;
	ASSERT_TRUE(Function->SetFunctionExpressions(Body));
	EXPECT_FALSE(Instance->GetAuthoredParameterReachability()->Validation);
	OutputX->Source = {Nested.Get(), 0, X};
	OutputY->Source = {Nested.Get(), 0, Y};
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(WrapperBody));
	const auto Recovered = Instance->GetAuthoredParameterReachability();
	ASSERT_TRUE(Recovered->Validation);
	EXPECT_TRUE(Sibling->SetScalarParameterValue(ParameterB->Metadata.Name, 0.5f));
}

TEST(FMaterialParameterPanelModelTests, MetadataNotificationsReachEachObserverAcrossUndoRedo)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	const auto Id = AddOpacity(Graph);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	bool RefreshRequested = false;
	FMaterialParameterPanelModel First(Base.Get()), Second(Instance.Get(), [&] { RefreshRequested = true; });
	Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Base, Id, "Coverage"));
	EXPECT_TRUE(First.NeedsRefresh());
	EXPECT_TRUE(RefreshRequested);
	EXPECT_TRUE(Second.NeedsRefresh());
	First.Refresh();
	EXPECT_FALSE(First.NeedsRefresh());
	EXPECT_TRUE(Second.NeedsRefresh());
	Second.Refresh();
	ASSERT_NE(FindEntry(Second, Id), nullptr);
	EXPECT_EQ(FindEntry(Second, Id)->Definition->Name, FName("Coverage"));
	RefreshRequested = false;
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(RefreshRequested);
	EXPECT_TRUE(Second.NeedsRefresh());
	Second.Refresh();
	EXPECT_EQ(FindEntry(Second, Id)->Definition->Name, "Opacity");
	RefreshRequested = false;
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(RefreshRequested);
	EXPECT_TRUE(Second.NeedsRefresh());
	Second.Refresh();
	EXPECT_EQ(FindEntry(Second, Id)->Definition->Name, FName("Coverage"));
	Transactions->Reset();
}

TEST(FMaterialParameterPanelModelTests, ParentPackageReplacementInvalidatesRetainedRows)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("ParameterPanelReload");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/ParameterPanelReload/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ParameterPanelReload/Base", Path));
	DMaterial* Base = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Base));
	Testing::FMaterialTestGraph Graph;
	const auto Id = AddOpacity(Graph);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	MaterialEditor::FMaterialParameterPanelModel Model(Instance.Get());
	ASSERT_TRUE(Base->SetScalarParameterValue("Opacity", .25f));
	Model.Refresh();
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), .25f);
	auto Reload = ReloadPackages({.Packages = {Base->GetPackage()}});
	ASSERT_TRUE(Reload.Wait());
	EXPECT_NE(Instance->GetParent(), Base);
	EXPECT_TRUE(Model.NeedsRefresh());
	Model.Refresh();
	ASSERT_NE(FindEntry(Model, Id), nullptr);
	EXPECT_FLOAT_EQ(FindEntry(Model, Id)->Value.GetScalar(), 1.f);
	EXPECT_EQ(FindEntry(Model, Id)->Source, Instance->GetParent());
}
