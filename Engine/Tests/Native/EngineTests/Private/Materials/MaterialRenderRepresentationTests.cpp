#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/PackageCapture.h"
#include "DObject/Property.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/PackageSerialization.h"
#include "Asset/AssetImportData.h"
#include "Asset/OfflinePreparation.h"
#include "NativeAssetTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Texture/Texture2D.h"
#include "Components/PropertyEditValidation.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "AssetRegistry/Scan.h"
#include "Materials/MaterialInstance.h"
#include "../../../MaterialTestGraph.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Package.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionIO.h"
#include "NativePackageUnloadTestSupport.h"
#include "EngineTestEnvironment.h"
#include <gtest/gtest.h>

TEST(FDefaultMaterialTests, LoadsNeutralDefaultMaterial)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	const Durin::FAssetCatalogRefreshResult Refresh =
		Durin::RefreshAssetRegistry(
			Durin::EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Refresh) << (Refresh.Errors.empty()
		? "Asset catalog refresh failed without a diagnostic."
		: Durin::FormatAssetRegistryError(Refresh.Errors.front()));
	Durin::Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto* Default = Durin::DMaterial::GetDefaultMaterial();
	ASSERT_NE(Default, nullptr);
	EXPECT_EQ(Default->GetStaticProperties().ShadingModel, Durin::EMaterialShadingModel::DefaultLit);
	EXPECT_FALSE(Default->GetStaticProperties().bTwoSided);
	Defaults.Reset();
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	Durin::FPackagePath DefaultPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath));
	ASSERT_TRUE(Durin::UnloadPackage(DefaultPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDefaultMaterialTests, MissingEngineContentLeavesDefaultMaterialUnset)
{
	Durin::DMaterial::ShutdownDefaultMaterials();
	Durin::FPackagePath DefaultPath;
	if (Durin::FPackagePath::TryCreate(Durin::DMaterial::DefaultMaterialPackagePath, DefaultPath))
	{
		ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(DefaultPath));
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const std::filesystem::path Root =
		Durin::Testing::CreateTestFixtureDirectory("MissingDefaultMaterial");
	const std::array Definitions{
		Durin::FMountPoint{
			.VirtualRoot = "/Engine/",
			.Owner = Durin::EMountOwner::Engine,
			.Root = Root,
			.bAutoScan = true,
			.bContentWritable = false}};
	Durin::Testing::FScopedMountRegistryFixture Registry(Definitions);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	EXPECT_FALSE(Durin::DMaterial::InitDefaultMaterials());
	EXPECT_FALSE(Durin::DMaterial::GetDefaultMaterial());
	Durin::DMaterial::ShutdownDefaultMaterials();
}

TEST(FMaterialRenderRepresentationTests, TextureSamplingOverridesResolveAndClear)
{
	using namespace Durin;
	auto* Root = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	Testing::FMaterialTestGraph Graph;
	auto* Sample = Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("IndependentTexture");
	const FMaterialParameterInfo Info{.Name = Sample->Metadata.Name};
	auto& Definition = Sample->DefaultValue;
	Definition.SamplerSource = ESamplerSourceMode::SharedClamp;
	Definition.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(Graph.ApplyTo(*Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	auto Value = FMaterialParameterValue::MakeTexture(nullptr);
	Value.GetTexture().SamplerSource = ESamplerSourceMode::SharedWrap;
	Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
	ASSERT_TRUE(Child->SetParameterValueByInfo(Info, Value));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Value.GetTexture().SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::Black);
	ASSERT_TRUE(Child->ClearParameterValueByInfo(EMaterialParameterType::Texture, Info));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(EMaterialParameterType::Texture, Info, Resolved));
	EXPECT_EQ(Resolved.Value.GetTexture().SamplerSource, Definition.SamplerSource);
	EXPECT_EQ(Resolved.Value.GetTexture().TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDynamicMaterialRenderingTests, DynamicClearRemovesOrphansWithoutAnAcceptedParentProgram)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	auto* Dynamic = DMaterialInstanceDynamic::Create(Parent, nullptr, "DynamicClearChild");
	ASSERT_TRUE(Dynamic);
	const auto Id = Base->FindParameterDefinition(EMaterialParameterType::Scalar, FName("Roughness"))->GetParameterInfo();
	ASSERT_TRUE(Dynamic->SetParameterValueByInfo(Id, FMaterialParameterValue::MakeScalar(.25f)));
	ASSERT_TRUE(Parent->SetParentEditorOnly(nullptr));
	EXPECT_TRUE(Dynamic->IsParameterValueOrphanByInfo(EMaterialParameterType::Scalar, Id));
	uint64 Notifications = 0;
	const auto Listener = Dynamic->GetParameterChanges().AddLambda([&] { ++Notifications; });
	const std::array Rejected{
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Id),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = FName("Missing")}, FMaterialParameterValue::MakeScalar(.5f)),
	};
	EXPECT_FALSE(Dynamic->ApplyDynamicParameterUpdates(Rejected));
	EXPECT_TRUE(Dynamic->HasLocalParameterValueByInfo(EMaterialParameterType::Scalar, Id));
	EXPECT_EQ(Notifications, 0u);
	EXPECT_TRUE(Dynamic->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Id));
	EXPECT_FALSE(Dynamic->HasLocalParameterValueByInfo(EMaterialParameterType::Scalar, Id));
	EXPECT_EQ(Notifications, 1u);
	const std::array NoOp{FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, {.Name = FName("Missing")})};
	EXPECT_TRUE(Dynamic->ApplyDynamicParameterUpdates(NoOp));
	EXPECT_EQ(Notifications, 1u);
	Dynamic->GetParameterChanges().Remove(Listener);
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDynamicMaterialRenderingTests, DynamicInstancesAreIndependentAndDoNotDirtyTheirOwningPackage)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("DynamicInstances");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/DynamicInstances/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/DynamicInstances/Material", Path));
	DMaterial* Base = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Base));
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	auto* First = DMaterialInstanceDynamic::Create(Base, Base, "First");
	auto* Second = DMaterialInstanceDynamic::Create(Base, Base, "Second");
	ASSERT_TRUE(First && Second);
	EXPECT_EQ(First->GetClass(), DMaterialInstanceDynamic::StaticClass());
	EXPECT_EQ(First->GetEditorOnlyData(), nullptr);
	EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(First, EObjectQueryScope::LiveOnly).empty());
	EXPECT_TRUE(First->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_FALSE(Base->GetPackage()->IsDirty());
	float Original = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue(FName("Roughness"), Original));
	ASSERT_TRUE(First->SetScalarParameterValue(FName("Roughness"), 0.23f));
	float Value = 0;
	ASSERT_TRUE(First->GetScalarParameterValue(FName("Roughness"), Value));
	EXPECT_FLOAT_EQ(Value, 0.23f);
	ASSERT_TRUE(Second->GetScalarParameterValue(FName("Roughness"), Value));
	EXPECT_FLOAT_EQ(Value, Original);
	EXPECT_FALSE(RequestMaterialRecompile(*First));
	EXPECT_EQ(First->GetParent(), Base);
	EXPECT_FALSE(First->SetPropertyOverrides({}));
	EXPECT_FALSE(First->SetAssetImportData(*NewObject<DAssetImportData>(First)));
	EXPECT_EQ(DMaterialInstanceDynamic::Create(First), nullptr);
	EXPECT_EQ(DMaterialInstanceDynamic::Create(nullptr), nullptr);
	auto* AssetInstance = NewObject<DMaterialInstanceConstant>();
	EXPECT_FALSE(AssetInstance->SetParentEditorOnly(First));
	FPropertyEditProposal Proposal;
	EXPECT_FALSE(First->PreEditChangeProperty(Proposal));
	EXPECT_FALSE(DuplicateObject(First, Durin::GetTransientPackage(), "ForbiddenDynamicCopy"));
	ASSERT_TRUE(First->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = FName("Roughness")}));
	ASSERT_TRUE(First->GetScalarParameterValue(FName("Roughness"), Value));
	EXPECT_FLOAT_EQ(Value, Original);
	EXPECT_FALSE(Base->GetPackage()->IsDirty());
	// Transient children do not enter the saved asset's object graph.
	auto Saved = SavePackageDetailed(Base->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	MarkAsGarbage(First);
	MarkAsGarbage(Second);
	MarkAsGarbage(AssetInstance);
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDynamicMaterialRenderingTests, DynamicParameterBatchesCommitAtomicallyOnceAndRollbackFailures)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic) = {Graph.Parameter("Metallic")};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Graph.Parameter<DMaterialExpressionVector4Parameter>("roughness")};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	auto* Dynamic = DMaterialInstanceDynamic::Create(Base, nullptr, "DynamicBatch");
	ASSERT_TRUE(Dynamic);
	const auto* Metallic = Dynamic->FindParameterDefinition(EMaterialParameterType::Scalar, FName("Metallic"));
	const auto* Roughness = Dynamic->FindParameterDefinition(EMaterialParameterType::Scalar, FName("Roughness"));
	const auto* BaseColor = Dynamic->FindParameterDefinition(EMaterialParameterType::Vector4, FName("roughness"));
	ASSERT_TRUE(Metallic && Roughness && BaseColor);
	uint64 Notifications = 0;
	const auto Listener = Dynamic->GetParameterChanges().AddLambda([&] { ++Notifications; });
	const std::array Updates{
		FMaterialDynamicParameterUpdate::SetByInfo(Metallic->GetParameterInfo(),
			FMaterialParameterValue::MakeScalar(0.31f)),
		FMaterialDynamicParameterUpdate::SetByInfo(Roughness->GetParameterInfo(),
			FMaterialParameterValue::MakeScalar(0.72f)),
		FMaterialDynamicParameterUpdate::SetByInfo(BaseColor->GetParameterInfo(),
			FMaterialParameterValue::MakeVector4({0.2, 0.4, 0.6, 1.0})),
	};
	ASSERT_TRUE(Dynamic->ApplyDynamicParameterUpdates(Updates));
	EXPECT_EQ(Notifications, 1u);
	float Scalar = 0;
	ASSERT_TRUE(Dynamic->GetScalarParameterValue(FName("Metallic"), Scalar));
	EXPECT_FLOAT_EQ(Scalar, 0.31f);
	ASSERT_TRUE(Dynamic->GetScalarParameterValue(FName("Roughness"), Scalar));
	EXPECT_FLOAT_EQ(Scalar, 0.72f);

	const std::array NoOpUpdates{
		FMaterialDynamicParameterUpdate::SetByInfo(Metallic->GetParameterInfo(),
			FMaterialParameterValue::MakeScalar(0.31f)),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = FName("Missing")},
			FMaterialParameterValue::MakeScalar(0.5f)),
	};
	const auto NoOp = Dynamic->ApplyDynamicParameterUpdates(NoOpUpdates);
	ASSERT_FALSE(NoOp);
	EXPECT_EQ(Notifications, 1u);

	const std::array DuplicateUpdates{
		FMaterialDynamicParameterUpdate::SetByInfo(Metallic->GetParameterInfo(),
			FMaterialParameterValue::MakeScalar(0.9f)),
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Metallic->GetParameterInfo()),
	};
	const auto Duplicate = Dynamic->ApplyDynamicParameterUpdates(DuplicateUpdates);
	ASSERT_FALSE(Duplicate);
	ASSERT_TRUE(Dynamic->GetScalarParameterValue(FName("Metallic"), Scalar));
	EXPECT_FLOAT_EQ(Scalar, 0.31f);

	const std::array ClearUpdates{
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Metallic->GetParameterInfo()),
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Roughness->GetParameterInfo()),
	};
	ASSERT_TRUE(Dynamic->ApplyDynamicParameterUpdates(ClearUpdates));
	EXPECT_EQ(Notifications, 2u);
	EXPECT_TRUE(Dynamic->HasLocalParameterValueByInfo(EMaterialParameterType::Vector4, Roughness->GetParameterInfo()));
	EXPECT_FALSE(Dynamic->HasLocalParameterValueByInfo(EMaterialParameterType::Scalar, Roughness->GetParameterInfo()));
	const std::array ReachableClearNoOp{
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Metallic->GetParameterInfo())};
	ASSERT_TRUE(Dynamic->ApplyDynamicParameterUpdates(ReachableClearNoOp));
	EXPECT_EQ(Notifications, 2u);

	Dynamic->GetParameterChanges().Remove(Listener);
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDynamicMaterialRenderingTests, InterpolationCommitsEachStepAndKeepsCopiedTextures)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("Texture"), 1};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	auto* First = DMaterialInstanceDynamic::Create(Base);
	auto* Second = DMaterialInstanceDynamic::Create(Base);
	auto* Result = DMaterialInstanceDynamic::Create(Base);
	ASSERT_TRUE(First && Second && Result);
	const auto Roughness = FName("Roughness");
	const auto TextureName = FName("Texture");
	auto* Texture = NewObject<DTexture2D>();
	ASSERT_TRUE(First->SetScalarParameterValue(Roughness, .25f));
	ASSERT_TRUE(Second->SetScalarParameterValue(Roughness, .75f));
	ASSERT_TRUE(First->SetTextureParameterValue(TextureName, Texture));
	ASSERT_TRUE(Second->SetTextureParameterValue(TextureName, NewObject<DTexture2D>()));
	ASSERT_TRUE(Result->CopyInterpParameters(*First));
	DTexture* Bound = nullptr;
	EXPECT_TRUE(Result->GetTextureParameterValue(TextureName, Bound));
	EXPECT_EQ(Bound, Texture);
	const auto ReadRoughness = [&] {
		float Value = 0.f;
		EXPECT_TRUE(Result->GetScalarParameterValue(Roughness, Value));
		return Value;
	};
	EXPECT_FLOAT_EQ(ReadRoughness(), .25f);
	uint64 Notifications = 0;
	const auto Listener = Result->GetParameterChanges().AddLambda([&] { ++Notifications; });
	EXPECT_TRUE(Result->InterpolateMaterialInstanceParams(*Result, *Second, .5f));
	EXPECT_FLOAT_EQ(ReadRoughness(), .5f);
	EXPECT_TRUE(Result->InterpolateMaterialInstanceParams(*First, *Second, .5f));
	EXPECT_EQ(Notifications, 1u);
	EXPECT_TRUE(Result->GetTextureParameterValue(TextureName, Bound));
	EXPECT_EQ(Bound, Texture);
	EXPECT_FALSE(Result->InterpolateMaterialInstanceParams(*First, *Second, 2.f));
	EXPECT_FLOAT_EQ(ReadRoughness(), .5f);
	EXPECT_EQ(Notifications, 1u);
	EXPECT_TRUE(Result->CopyScalarAndVectorParameters(*Second));
	EXPECT_FLOAT_EQ(ReadRoughness(), .75f);
	EXPECT_TRUE(Result->GetTextureParameterValue(TextureName, Bound));
	EXPECT_EQ(Bound, Texture);
	Result->ClearParameterValues();
	EXPECT_FALSE(Result->HasLocalParameterValueByInfo(EMaterialParameterType::Texture, {.Name = TextureName}));
	EXPECT_FALSE(Result->HasLocalParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = Roughness}));
	Result->GetParameterChanges().Remove(Listener);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FDynamicMaterialRenderingTests, MixedBatchUpdatesOverridesAcrossFeatureLevels)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	auto* Low = Graph.Parameter("Mobile");
	auto* High = Graph.Parameter("Desktop");
	Low->DefaultValue = .25f;
	High->DefaultValue = .5f;
	auto* Switch = Graph.Add<DMaterialExpressionFeatureLevelSwitch>();
	Switch->DefaultValue.Connection = {Low};
	Switch->SM5 = {High};
	Switch->SM6 = {High};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Switch};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	Base->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialShaderPrecompileMode::Synchronous);
	auto* Child = DMaterialInstanceDynamic::Create(Base);
	ASSERT_TRUE(Child);
	const auto Check = [Child](ERHIFeatureLevel Level, FName Name, float Expected) {
		const auto Map = Child->GetGameThreadShaderMap(Level);
		ASSERT_TRUE(Map);
		EXPECT_TRUE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Name}));
		float Value;
		ASSERT_TRUE(Child->GetScalarParameterValue(Name, Value));
		EXPECT_FLOAT_EQ(Value, Expected);
	};
	ASSERT_TRUE(Child->SetScalarParameterValue("Mobile", 0.75f));
	Check(ERHIFeatureLevel::SM5, "Desktop", 0.5f);
	Check(ERHIFeatureLevel::ES3_1, "Mobile", 0.75f);
	const std::array Batch{
		FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, {.Name = "Mobile"}),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Desktop"}, FMaterialParameterValue::MakeScalar(0.875f))};
	ASSERT_TRUE(Child->ApplyDynamicParameterUpdates(Batch));
	Check(ERHIFeatureLevel::ES3_1, "Mobile", 0.25f);
	Check(ERHIFeatureLevel::SM5, "Desktop", 0.875f);
	MarkAsGarbage(Child);
	MarkAsGarbage(Base);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialRenderRepresentationTests, FunctionDefaultsBeforeFirstUseRespectQualitySpecificInputs)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, FGuid::NewGuid(), .125f));
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	auto* Quality = Graph.Add<DMaterialExpressionQualitySwitch>();
	Quality->High = {Call};
	Quality->Low = {Graph.Parameter("Coarse")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Quality};
	ASSERT_TRUE(Graph.ApplyTo(*Root));
	ASSERT_FALSE(Root->GetGameThreadShaderMap());
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	ASSERT_TRUE(Weight->SetParameterValue("Weight", FMaterialParameterMetadata(FMaterialParameterValue::MakeScalar(.625f)),
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	float Value = 0;
	ASSERT_TRUE(Root->GetScalarParameterValue("Weight", Value));
	EXPECT_FLOAT_EQ(Value, .625f);
	EXPECT_FALSE(Root->GetGameThreadShaderMap());
	const auto High = Testing::CompileForRendering(*Root, EMaterialQualityLevel::High);
	const auto Low = Testing::CompileForRendering(*Root, EMaterialQualityLevel::Low);
	ASSERT_TRUE(High && Low);
	EXPECT_TRUE(High->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Weight"}));
	EXPECT_FALSE(High->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Coarse"}));
	EXPECT_TRUE(Low->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Coarse"}));
	EXPECT_FALSE(Low->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Weight"}));
}
