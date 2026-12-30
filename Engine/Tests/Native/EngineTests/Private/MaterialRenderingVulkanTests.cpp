#include "SceneQualificationFrame.h"
#include "VolumeTrackTestSupport.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"
#include "Misc/FileHelper.h"
#include "Image/ImageDecoder.h"
#include "Yaml/Yaml.h"
#include "PostProcessFadeTestSupport.h"
#include "EngineTestEnvironment.h"
#include "Actors/PostProcessVolume.h"
#include "Engine/World.h"
#include "Engine/WorldSubsystem.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "RenderingTest.h"
#include "AssetSceneTest.h"
#include "InstanceSceneTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "RHIGlobals.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/SceneInterface.h"
#include "../../MaterialTestGraph.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "MaterialCollectionRenderTestSupport.h"
#include "MaterialPreviewWorld.h"
#include "Actors/DirectionalLightActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "InspectionMaterialTestSupport.h"
#include "MeshShaderEnvironment.h"
#include "Actors/StaticMeshActor.h"
#include "StaticMesh/StaticMesh.h"
#include "CustomVisualizationTestSupport.h"
#include "Asset/PackageReload.h"
#include "QualificationViewPreparation.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"
#include "Texture/TextureCube.h"
#include "Image/Image.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "SceneView.h"
#include "SceneViewProjection.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/Engine.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Math/Operations.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "StaticMesh/StaticMeshResources.h"
#include <gtest/gtest.h>
#include "Misc/MountPathTestSupport.h"
#include "GeometryViewTestSupport.h"

namespace Durin::Tests
{
	[[maybe_unused]] auto* Cache = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FDerivedDataCacheEnvironment);
	[[maybe_unused]] auto* ShaderEnvironment = testing::AddGlobalTestEnvironment(
		new FMeshShaderEnvironment());
	[[maybe_unused]] auto* Builtins = testing::AddGlobalTestEnvironment(new Testing::FAssetForgeBuiltinsEnvironment);
}

// Keep all cases in this suite so the process uses one RHI device.
using FMaterialRenderingVulkanTests = Durin::Testing::FAssetSceneTest;

TEST_F(FMaterialRenderingVulkanTests, TextureAndBrightnessOverridesChangePixels)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(
			NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Sample->Id = FGuid::NewGuid();
		Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "DynamicTexture"};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Brightness(
			NewObject<DMaterialExpressionScalarParameter>());
		Brightness->Id = FGuid::NewGuid();
		Brightness->Metadata = {.Id = FGuid::NewGuid(), .Name = Sample->Metadata.Name};
		Brightness->DefaultValue = 1.0f;
		TStrongObjectPtr<DMaterialExpressionMultiply> Product(NewObject<DMaterialExpressionMultiply>());
		Product->Id = FGuid::NewGuid();

		Product->A = {Sample.Get(), 1};
		Product->B = {Brightness.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Product.Get()};
		const std::array<DMaterialExpression*, 3> Expressions{Sample.Get(), Brightness.Get(), Product.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
		TStrongObjectPtr<DMaterialInstanceConstant> Parent(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(Parent->SetParentEditorOnly(Material.Get()));
		TStrongObjectPtr<DMaterialInstanceDynamic> Instance(DMaterialInstanceDynamic::Create(Parent.Get()));
		ASSERT_TRUE(Instance);
		TStrongObjectPtr<DTexture2D> RedTexture(NewObject<DTexture2D>());
		TStrongObjectPtr<DTexture2D> GreenTexture(NewObject<DTexture2D>());
		const auto SetColor = [](DTexture2D& Texture, uint8 Red, uint8 Green) {
			auto Platform = std::make_unique<FTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			FByteBuffer Pixel{std::byte{Red}, std::byte{Green}, std::byte{0}, std::byte{255}};
			Platform->Mips.push_back({FSharedByteBuffer::Take(std::move(Pixel)), 1, 1, 4});
			Texture.SetPlatformData(std::move(Platform));
			Texture.UpdateResource();
		};
		SetColor(*RedTexture, 255, 0);
		SetColor(*GreenTexture, 0, 255);
		ASSERT_TRUE(Parent->SetTextureParameterValue(Sample->Metadata.Name, RedTexture.Get()));
		Tests::FMaterialPreviewWorld Preview;
		ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Instance.Get()));
		auto* Owner = Preview.World->GetRenderScene();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.MaterialTimeSeconds = 0;
		const auto Desc = FRHITextureCreateDesc::Create2D("DynamicMaterial", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		const auto Capture = [&](FByteBuffer& Pixels) {
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View, Desc, &Pixels), ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 192u * 108u * 4u);
		};
		FByteBuffer Red, Green, Dim, Restored;
		ASSERT_NO_FATAL_FAILURE(Capture(Red));
		ASSERT_TRUE(Instance->SetTextureParameterValue(Sample->Metadata.Name, GreenTexture.Get()));
		ASSERT_NO_FATAL_FAILURE(Capture(Green));
		ASSERT_TRUE(Instance->SetScalarParameterValue(Brightness->Metadata.Name, 0.25f));
		ASSERT_NO_FATAL_FAILURE(Capture(Dim));
		ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = Brightness->Metadata.Name}));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_EQ(Restored, Green);
		ASSERT_TRUE(Parent->SetScalarParameterValue(Brightness->Metadata.Name, 0.25f));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_EQ(Restored, Dim);
		ASSERT_TRUE(Instance->SetTextureParameterValue(Sample->Metadata.Name, nullptr));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		const auto Empty = Restored;
		ASSERT_TRUE(Parent->SetTextureParameterValue(Sample->Metadata.Name, GreenTexture.Get()));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_EQ(Restored, Empty);
		ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Texture, {.Name = Sample->Metadata.Name}));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_NE(Restored, Empty);
		EXPECT_EQ(Restored, Dim);
		size_t Changed = 0;
		for (size_t I = 0; I < Red.size(); I += 4)
		{
			if (Red[I] > Red[I + 1] && Green[I + 1] > Green[I] && Dim[I + 1] < Green[I + 1]) ++Changed;
		}
		EXPECT_GT(Changed, 1000u);
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, MaterialTimeChangesPixels)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
		TStrongObjectPtr<DMaterialExpressionVertexInterpolator> Red(NewObject<DMaterialExpressionVertexInterpolator>());
		TStrongObjectPtr<DMaterialExpressionVertexInterpolator> Green(NewObject<DMaterialExpressionVertexInterpolator>());
		TStrongObjectPtr<DMaterialExpressionMakeVector3> Color(NewObject<DMaterialExpressionMakeVector3>());
		const std::array<DMaterialExpression*, 4> Expressions{Time.Get(), Red.Get(), Green.Get(), Color.Get()};
		for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
		Red->Input.Connection = Green->Input.Connection = {Time.Get()};
		Color->X.Connection = {Red.Get()};
		Color->Y.Connection = {Green.Get()};
		Color->Z.Connection = {Time.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
		Tests::FMaterialPreviewWorld Preview;
		ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Material.Get()));
		auto* Owner = Preview.World->GetRenderScene();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192;
		View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		const auto Desc = FRHITextureCreateDesc::Create2D("MaterialTime", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		std::array<FByteBuffer, 3> Pixels;
		const std::array Times{0.125, 0.75, 0.125};
		for (size_t Frame = 0; Frame < Times.size(); ++Frame)
		{
			View.MaterialTimeSeconds = Times[Frame];
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View, Desc, &Pixels[Frame]), ERenderViewResult::Success);
		}
		ASSERT_EQ(Pixels[0].size(), 192u * 108u * 4u);
		ASSERT_EQ(Pixels[0].size(), Pixels[1].size());
		EXPECT_EQ(Pixels[0], Pixels[2]);
		size_t BrighterPixels = 0;
		for (size_t Pixel = 0; Pixel < Pixels[0].size(); Pixel += 4)
		{
			const auto Channel = [&](size_t Lane) { return std::to_integer<int>(Pixels[1][Pixel + Lane]); };
			if (Channel(0) <= std::to_integer<int>(Pixels[0][Pixel]) + 32) continue;
			++BrighterPixels;
			// Both vertex reads share one crossing. Blue reads time directly in the pixel stage.
			ASSERT_NEAR(Channel(0), Channel(2), 1);
			ASSERT_NEAR(Channel(1), Channel(2), 1);
		}
		EXPECT_GT(BrighterPixels, 1000u);
	}
}

TEST_F(FMaterialRenderingVulkanTests, InstanceTintChangesAndRestoresTheImage)
{
	using namespace Durin;
	Tests::FInstanceScene Grid(Rendering->GetRenderer());
	ASSERT_NO_FATAL_FAILURE(Grid.Initialize());
	FByteBuffer Original, Changed, Restored;
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Original));
	size_t Red = 0, Green = 0;
	for (size_t Pixel = 0; Pixel < Original.size(); Pixel += 4)
	{
		const auto R = uint8(Original[Pixel]);
		const auto G = uint8(Original[Pixel + 1]);
		Red += R > 30 && R > 2 * G;
		Green += G > 30 && G > 2 * R;
	}
	EXPECT_GT(Red, 0u);
	EXPECT_GT(Green, 0u);
	ASSERT_TRUE(Grid.Mesh->SetInstanceCustomData(1, 0, std::array{0.f, 0.f, 1.f}));
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Changed));
	size_t Blue = 0;
	for (size_t Pixel = 0; Pixel < Changed.size(); Pixel += 4)
		Blue += Changed[Pixel + 2] > Changed[Pixel] && Original[Pixel] > Original[Pixel + 2];
	EXPECT_GT(Blue, 0u);
	ASSERT_TRUE(Grid.Mesh->SetInstanceCustomData(1, 0, std::array{1.f, 0.f, 0.f}));
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Restored));
	EXPECT_EQ(Original, Restored);
}

TEST_F(FMaterialRenderingVulkanTests, RemovingAndRestoringInstancesUpdatesTheImage)
{
	using namespace Durin;
	Tests::FInstanceScene Grid(Rendering->GetRenderer());
	ASSERT_NO_FATAL_FAILURE(Grid.Initialize());
	const auto Instances = Grid.Mesh->ExportRenderInstances();
	ASSERT_FALSE(Instances.empty());
	FByteBuffer Original, Reduced, Empty, Restored;
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Original));
	ASSERT_TRUE(Grid.Mesh->RemoveRenderInstance(Instances.front().Id));
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Reduced));
	EXPECT_NE(Reduced, Original);
	ASSERT_TRUE(Grid.Mesh->SetRenderInstances({}));
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Empty));
	EXPECT_NE(Empty, Reduced);
	ASSERT_TRUE(Grid.Mesh->SetRenderInstances(Instances));
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Restored));
	EXPECT_EQ(Restored, Original);
}

TEST_F(FMaterialRenderingVulkanTests,
	WorldParametersDriveMaterialColorsAndMasking)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		FCollectionRenderMaterial Inputs;
		ASSERT_NO_FATAL_FAILURE(Inputs.Initialize());
		FWorldSubsystemRegistration Registration(FSubsystemDescriptor{.Type = DMaterialParameterCollectionSubsystem::StaticClass()});
		FMaterialPreviewWorld RedFixture, GreenFixture;
		ASSERT_NO_FATAL_FAILURE(RedFixture.Initialize(Renderer, Inputs.Material.Get()));
		ASSERT_NO_FATAL_FAILURE(GreenFixture.Initialize(Renderer, Inputs.Material.Get()));
		auto* RedWorld = RedFixture.World->GetRenderScene();
		auto* GreenWorld = GreenFixture.World->GetRenderScene();
		auto* State = GreenFixture.World->GetSubsystem<DMaterialParameterCollectionSubsystem>();
		ASSERT_TRUE(State);
		ASSERT_TRUE(State->SetValue(*Inputs.Collection, "Color", FVector4(0, 1, 0, 0)));
		GreenFixture.World->SendAllEndOfFrameUpdates();
		const auto View = CollectionView();
		const auto Desc = FRHITextureCreateDesc::Create2D("CollectionColors", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		const auto RenderCollection = [&](FSceneInterface* Scene, FByteBuffer& Pixels) {
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Desc, &Pixels), ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 192u * 108u * 4u);
		};
		auto CountDominant = [](const FByteBuffer& Pixels, size_t Channel) {
			size_t Count = 0;
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
				Count += std::to_integer<int>(Pixels[Offset + Channel]) > 100
					&& std::to_integer<int>(Pixels[Offset + (Channel + 1) % 3]) < 50
					&& std::to_integer<int>(Pixels[Offset + (Channel + 2) % 3]) < 50;
			return Count;
		};
		FByteBuffer Red, Green, Repeated, Blue;
		ASSERT_NO_FATAL_FAILURE(RenderCollection(RedWorld, Red));
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Green));
		EXPECT_GT(CountDominant(Red, 0), 1000u);
		EXPECT_GT(CountDominant(Green, 1), 1000u);
		for (auto* Scene : {RedWorld, GreenWorld})
		{
			ASSERT_NO_FATAL_FAILURE(RenderCollection(Scene, Repeated));
			EXPECT_EQ(Repeated, Scene == RedWorld ? Red : Green);
		}
		ASSERT_TRUE(State->SetValue(*Inputs.Collection, "Color", FVector4(0, 0, 1, 0)));
		GreenFixture.World->SendAllEndOfFrameUpdates();
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Blue));
		EXPECT_GT(CountDominant(Blue, 2), 1000u);
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Repeated));
		EXPECT_EQ(Repeated, Blue);
		ASSERT_NO_FATAL_FAILURE(RenderCollection(RedWorld, Repeated));
		EXPECT_EQ(Repeated, Red);
		ASSERT_TRUE(State->ClearValue(*Inputs.Collection, "Color"));
		GreenFixture.World->SendAllEndOfFrameUpdates();
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Repeated));
		EXPECT_EQ(Repeated, Red);
		ASSERT_TRUE(State->SetValue(*Inputs.Collection, "Color", FVector4(0, 1, 0, 0)));
		GreenFixture.World->SendAllEndOfFrameUpdates();

		const auto* Color = Inputs.Collection->FindDeclaration("Color");
		ASSERT_TRUE(Color);
		ASSERT_TRUE(Inputs.Collection->SetDefaultValue(Color->Id, FVector4(0, 0, 1, 0)));
		RedFixture.World->SendAllEndOfFrameUpdates();
		GreenFixture.World->SendAllEndOfFrameUpdates();
		ASSERT_NO_FATAL_FAILURE(RenderCollection(RedWorld, Repeated));
		EXPECT_EQ(Repeated, Blue);
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Repeated));
		EXPECT_EQ(Repeated, Green);

		ASSERT_TRUE(State->SetValue(*Inputs.Collection, "Mask", FVector4(0, 0, 0, 0)));
		GreenFixture.World->SendAllEndOfFrameUpdates();
		ASSERT_NO_FATAL_FAILURE(RenderCollection(GreenWorld, Repeated));
		EXPECT_NE(Repeated, Green);

	}
}

TEST_F(FMaterialRenderingVulkanTests, SamplerChangesAffectTextureFiltering)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	// U=.49 selects the last red texel with point filtering and blends in blue
	// with linear filtering. All six faces use the same mip-zero footprint.
	FByteBuffer Pixels(8 * 8 * 4);
	for (uint32 I = 0; I < 64; ++I)
	{
		Pixels[I * 4 + (I % 8 < 4 ? 0 : 2)] = std::byte{255};
		Pixels[I * 4 + 3] = std::byte{255};
	}
	auto ImageData = Image::FImage::TryCreate({.Width = 8, .Height = 8,
		.Format = Image::ERawImageFormat::RGBA8}, std::move(Pixels));
	ASSERT_TRUE(ImageData);
	for (bool Cube : {false, true})
	{
		SCOPED_TRACE(Cube ? "Cube" : "2D");
		TStrongObjectPtr<DTexture> Asset(Cube ? static_cast<DTexture*>(NewObject<DTextureCube>()) : NewObject<DTexture2D>());
		auto SetFilter = [&](ETextureFilter Filter) {
			if (Cube) Cast<DTextureCube>(Asset.Get())->Filter = Filter;
			else Cast<DTexture2D>(Asset.Get())->Filter = Filter;
		};
		SetFilter(ETextureFilter::Nearest);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionTextureParameter> Sample(Cube
			? static_cast<DMaterialExpressionTextureParameter*>(NewObject<DMaterialExpressionTextureSampleParameterCube>())
			: NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Sample->Id = FGuid::NewGuid();
		Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Bands"};
		Sample->DefaultValue = FMaterialParameterValue::MakeTexture(Asset.Get()).GetTexture();
		if (Cube) Cast<DMaterialExpressionTextureSampleParameterCube>(Sample.Get())->Direction.SetConstant({1, 0, .02f});
		else Cast<DMaterialExpressionTextureSampleParameter2D>(Sample.Get())->UV.SetConstant({.49f, .5f});
		FMaterialStaticProperties Properties;
		Properties.ShadingModel = EMaterialShadingModel::Unlit;
		Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(), 1};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Sample.Get()}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady());

		FTextureSource Source;
		if (Cube)
		{
			const auto Face = ImageData->GetView();
			ASSERT_TRUE(Source.InitCube(std::array{Face, Face, Face, Face, Face, Face}, 4));
		}
		else ASSERT_TRUE(Source.Init2D(ImageData->GetView(), 4));
		Asset->SetSource(std::move(Source));
		Asset->BeginCachePlatformData();
		Tests::FMaterialPreviewWorld Preview;
		ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Material.Get()));
		auto* Scene = Preview.World->GetRenderScene();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		const auto Desc = FRHITextureCreateDesc::Create2D("SamplerOrder", 96, 96, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		using FChannels = std::array<bool, 3>;
		constexpr FChannels Red{true, false, false}, Blend{true, false, true};
		const auto Draw = [&](FChannels Lit) {
			FByteBuffer Data;
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Desc, &Data), ERenderViewResult::Success);
			ASSERT_EQ(Data.size(), 96u * 96u * 4u);
			for (uint32 C = 0; C < 3; ++C)
			{
				const auto Value = std::to_integer<int>(Data[4 * (48 * 96 + 48) + C]);
				if (Lit[C]) { EXPECT_GT(Value, 100) << C; }
				else { EXPECT_LT(Value, 20) << C; }
			}
		};
		ASSERT_TRUE(Asset->FinishCachePlatformData());
		ASSERT_NO_FATAL_FAILURE(Draw(Red));
		SetFilter(ETextureFilter::Trilinear);
		Asset->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Draw(Blend));
		ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = "Bands"},
			FMaterialParameterValue::MakeTexture(Asset.Get(), ESamplerSourceMode::SharedClamp)));
		SetFilter(ETextureFilter::Nearest);
		Asset->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Draw(Blend));
		ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = "Bands"}, FMaterialParameterValue::MakeTexture(Asset.Get())));
		ASSERT_NO_FATAL_FAILURE(Draw(Red));
	}
	Defaults.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, CubeMaterialFacesMipsInstanceReplacementAndFallbacks)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	auto& Renderer = Rendering->GetRenderer();
	{
		constexpr std::array<std::array<uint8,3>, 6> FaceColors{{{255,0,0},{0,255,0},{0,0,255},{255,255,0},{255,0,255},{0,255,255}}};
		const std::array<FVector4,6> Directions{FVector4(1,0,0,0), FVector4(-1,0,0,0), FVector4(0,1,0,0), FVector4(0,-1,0,0), FVector4(0,0,1,0), FVector4(0,0,-1,0)};
		std::array<TStrongObjectPtr<DTextureCube>, 3> Cubes;
		for (uint32 Variant = 0; Variant < Cubes.size(); ++Variant)
		{
			Cubes[Variant] = TStrongObjectPtr<DTextureCube>(NewObject<DTextureCube>());
			auto Platform = std::make_unique<FTextureCubePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Face = 0; Face < 6; ++Face)
			{
				auto& Data = Platform->Faces[Face]; Data.PixelFormat = Platform->PixelFormat;
				for (uint32 Mip = 0; Mip < 2; ++Mip)
				{
					const uint32 Size = 2u >> Mip;
					FByteBuffer Pixels(Size * Size * 4);
					for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
					{
						for (uint32 C = 0; C < 3; ++C)
							Pixels[Pixel*4+C] = std::byte(Variant == 2 ? FaceColors[Pixel][C]
								: (Variant ^ Mip) ? 255-FaceColors[Face][C] : FaceColors[Face][C]);
						Pixels[Pixel*4+3] = std::byte{255};
					}
					Data.Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
				}
			}
			ASSERT_TRUE(Platform->IsValid());
			Cubes[Variant]->Filter = ETextureFilter::Nearest;
			Cubes[Variant]->SetPlatformData(std::move(Platform));
			Cubes[Variant]->UpdateResource();
		}
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> Sample(NewObject<DMaterialExpressionTextureSampleParameterCube>());
		Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"};
		Sample->DefaultValue = FMaterialParameterValue::MakeTextureCube(Cubes[0].Get()).GetTexture();
		Sample->ReadMode = EMaterialTextureReadMode::Level;
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> Direction(NewObject<DMaterialExpressionVector4Parameter>());
		Direction->Id = FGuid::NewGuid(); Direction->Metadata = {.Id = FGuid::NewGuid(), .Name = "Direction"}; Direction->DefaultValue = Directions[0];
		TStrongObjectPtr<DMaterialExpressionComponentMask> XYZ(NewObject<DMaterialExpressionComponentMask>());
		XYZ->Id = FGuid::NewGuid(); XYZ->Input = {Direction.Get()}; XYZ->SetChannels({true, true, true, false}); Sample->Direction = {XYZ.Get()};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
		Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"}; Sample->MipValue = {Mip.Get()};
		FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(),1};
		FMaterialStaticProperties Properties; Properties.ShadingModel = EMaterialShadingModel::Unlit; Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,4>{Sample.Get(),Direction.Get(),XYZ.Get(),Mip.Get()}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady());
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Instance);
		Tests::FMaterialPreviewWorld Preview;
		ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Instance.Get()));
		auto* Scene = Preview.World->GetRenderScene();
		FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = 96; View.UnconstrainedViewRect.Height = 96;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		const auto Capture = [&](const std::array<uint8,3>& Expected, DMaterialInterface* PreviewInstance = nullptr) {
			ASSERT_TRUE(Preview.Surface->SetMaterial(PreviewInstance ? PreviewInstance : Instance.Get()));
			Preview.World->SendAllEndOfFrameUpdates();
			FByteBuffer Pixels;
			const auto TargetDesc = FRHITextureCreateDesc::Create2D("CubeMaterialPixel", 96, 96, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto CheckPixel = [&](uint32 X) {
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				const uint32 Pixel = (48 * 96 + X) * 4;
				for (uint32 C = 0; C < 3; ++C)
				{
					if (Expected[C]) { EXPECT_GT(std::to_integer<int>(Pixels[Pixel+C]), 100) << C; }
					else { EXPECT_LT(std::to_integer<int>(Pixels[Pixel+C]), 20) << C; }
				}
			};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, TargetDesc, &Pixels), ERenderViewResult::Success);
			CheckPixel(48);
		};
		TStrongObjectPtr<DMaterialInstanceConstant> PreviewInstance(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(PreviewInstance->SetParentEditorOnly(Material.Get()));
		ASSERT_TRUE(PreviewInstance->SetTextureParameterValue("Cube", Cubes[1].Get()));
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[5], PreviewInstance.Get()));

		for (uint32 Face = 0; Face < 6; ++Face)
			for (uint32 Level = 0; Level < 2; ++Level)
			{
				SCOPED_TRACE(std::format("face {} mip {}", Face, Level));
				ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name}, FMaterialParameterValue::MakeVector4(Directions[Face])));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				auto Expected = FaceColors[Face]; if (Level) for (auto& C : Expected) C = 255-C;
				Capture(Expected);
			}
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[1].Get()));
		Capture(FaceColors[5]); // Replacing the resource inverts mip 1 again.
		Cubes[1]->SetPlatformData(std::make_unique<FTextureCubePlatformData>(*Cubes[0]->GetPlatformData()));
		Cubes[1]->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[0])); // Mip 1 inverts cyan to red.
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[2].Get()));
		ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", 0.f));
		// Independent cube projection inverse: sc/tc identify texel centers at
		// (u,v)=(.25/.75,.25/.75). Uniform face colors cannot detect these flips.
		for (uint32 Face = 0; Face < 6; ++Face)
		for (uint32 Corner = 0; Corner < 4; ++Corner)
		{
			SCOPED_TRACE(std::format("face {} corner {}", Face, Corner));
			const double S = (Corner & 1) ? .5 : -.5;
			const double T = (Corner & 2) ? .5 : -.5;
			const std::array<FVector4,6> CornerDirections{
				FVector4(1,-T,-S,0), FVector4(-1,-T,S,0),
				FVector4(S,1,T,0), FVector4(S,-1,-T,0),
				FVector4(S,-T,1,0), FVector4(-S,-T,-1,0)};
			ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name},
				FMaterialParameterValue::MakeVector4(CornerDirections[Face])));
			Capture(FaceColors[Corner]);
		}
		ASSERT_FALSE(Instance->SetTextureParameterValue("Cube", NewObject<DTexture2D>()));
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube", nullptr));
		Capture({255,255,255});

		FResolvedMaterialParameter Resolved; ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Texture, {.Name = Sample->Metadata.Name}, Resolved));
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
		ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
		Capture({0,0,0});
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		EXPECT_FALSE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, ConcurrentQualitiesKeepIndependentUniformBuffers)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	auto* Branch = Graph.Add<DMaterialExpressionQualitySwitch>();
	Branch->High = {Graph.Parameter("Fine")};
	Branch->Low = {Graph.Parameter("Coarse")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Branch};
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	const auto Level = FSceneInterface::GetDefaultFeatureLevel();
	for (const auto Quality : SupportedMaterialQualityLevels)
		ASSERT_TRUE(Testing::CompileForRendering(*Material, Quality, Level));
	auto* Low = Material->GetRenderBinding(Level, EMaterialQualityLevel::Low);
	auto* High = Material->GetRenderBinding(Level, EMaterialQualityLevel::High);
	ASSERT_TRUE(Low && High);
	ASSERT_EQ(&Low->Proxy, &High->Proxy);
	EnqueueRenderCommand("CheckQualityBuffers", [=](FRHICommandListImmediate& Commands) {
		FGeometryQualificationFrame Frame(Commands);
		auto Check = [&](const FMaterialRenderBinding& A, const FMaterialRenderBinding& B) {
			ASSERT_TRUE(A.EvaluateUniformExpressions_RenderThread());
			ASSERT_TRUE(B.EvaluateUniformExpressions_RenderThread());
			FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const auto& Map, auto& Cache) {
				if (Cache.GetRepresentation().GetResources().empty()) Cache.UpdateUniformBuffer(Commands, Map);
			});
			const auto Range = [Level](const FMaterialRenderBinding& Binding) {
				const auto& Map = Binding.GetMaterialNoFallback(Level)->GetRenderingThreadShaderMap();
				EXPECT_EQ(Map->GetCompilationOutput().Quality, Binding.Configuration.Quality);
				return Binding.GetUniformExpressionCache().GetRetainedUniformRange(Map.get());
			};
			const auto First = Range(A);
			const auto Second = Range(B);
			ASSERT_TRUE(First.ResourceOwner && Second.ResourceOwner);
			EXPECT_NE(First.ResourceOwner, Second.ResourceOwner);
		};
		Check(*High, *Low);
	});
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, ForwardDepthFollowsInstanceEditsAndFallback)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
	ASSERT_TRUE(Data.Initialize());
	auto& Renderer = Rendering->GetRenderer();
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialStaticProperties Properties;
	Properties.bTwoSided = true;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	TStrongObjectPtr<DMaterialInstanceConstant> Front(NewObject<DMaterialInstanceConstant>());
	FMaterialPropertyOverrides Depth;
	Depth.bOverrideDepthWritePolicy = true;
	Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Front->SetParentAndPropertyOverrides(Base.Get(), Depth));
	Tests::FMaterialPreviewWorld Preview;
	ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Front.Get(), .75));
	auto* Scene = Preview.World->GetRenderScene();
	const auto Level = Scene->GetFeatureLevel();
	auto* Device = Data.GetMaterial("DeviceDepth");
	ASSERT_TRUE(Device);
	Device->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect = {0, 0, 64, 64};
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, "DeviceDepth"));
	const auto CheckDepth = [&](int Expected) {
		Preview.World->SendAllEndOfFrameUpdates();
		FByteBuffer Pixels;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Tests::Inspection::TargetDesc(64, 64), &Pixels),
			ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 64u * 64u * 4u);
		EXPECT_NEAR(std::to_integer<int>(Pixels[(32 * 64 + 32) * 4]), Expected, 1);
	};
	// The unsubmitted material falls back to a depth-writing default.
	ASSERT_FALSE(Front->GetGameThreadShaderMap(Level));
	ASSERT_NO_FATAL_FAILURE(CheckDepth(225));
	ASSERT_FALSE(Front->GetGameThreadShaderMap(Level));
	Base->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Front->GetMaterialResourceStatus(Level).IsReady());
	ASSERT_EQ(Front->GetGameThreadShaderMap(Level), Base->GetGameThreadShaderMap(Level));
	auto* Actor = Preview.World->SpawnActor<AStaticMeshActor>();
	ASSERT_TRUE(Actor);
	auto* Back = Actor->GetStaticMeshComponent();
	Back->SetStaticMesh(Preview.Surface->GetStaticMesh());
	Back->SetWorldLocation({0, 0, .5});
	ASSERT_TRUE(Back->SetMaterial(Base.Get()));
	// sRGB-encoded device depth is 188 at .5 and 225 at .75.
	ASSERT_NO_FATAL_FAILURE(CheckDepth(188));
	ASSERT_NO_FATAL_FAILURE(CheckDepth(188));
	ASSERT_TRUE(Front->SetPropertyOverrides({}));
	ASSERT_NO_FATAL_FAILURE(CheckDepth(225));
	ASSERT_TRUE(Front->SetPropertyOverrides(Depth));
	ASSERT_NO_FATAL_FAILURE(CheckDepth(188));
}

TEST_F(FMaterialRenderingVulkanTests, ExplicitTextureLODVertexDisplacementMatchesNumericalDepth)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
	ASSERT_TRUE(GetBufferVisualizationData().Initialize());
	{
		// The identity view/projection maps world z directly to device depth.
		// Mip 0 supplies (0,0,1), mip 1 supplies zero, independently of UV/face.
		const auto MakePlatform = [] {
			auto Platform = std::make_unique<FTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Mip = 0; Mip < 2; ++Mip)
			{
				const uint32 Size = 2u >> Mip;
				FByteBuffer Pixels(Size * Size * 4);
				for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
				{
					Pixels[Pixel*4+2] = std::byte(Mip ? 0 : 255);
					Pixels[Pixel*4+3] = std::byte{255};
				}
				Platform->Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
			}
			return Platform;
		};
		TStrongObjectPtr<DTexture2D> Texture(NewObject<DTexture2D>());
		Texture->Filter = ETextureFilter::Nearest;
		Texture->SetPlatformData(MakePlatform()); Texture->UpdateResource();
		TStrongObjectPtr<DTextureCube> Cube(NewObject<DTextureCube>());
		auto CubePlatform = std::make_unique<FTextureCubePlatformData>();
		CubePlatform->PixelFormat = EPixelFormat::RGBA8_UNORM;
		for (auto& Face : CubePlatform->Faces) Face = std::move(*MakePlatform());
		ASSERT_TRUE(CubePlatform->IsValid());
		Cube->Filter = ETextureFilter::Nearest;
		Cube->SetPlatformData(std::move(CubePlatform)); Cube->UpdateResource();
		for (const bool bCube : {false, true})
		{
			SCOPED_TRACE(bCube ? "Cube" : "Texture2D");
			TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample2D(NewObject<DMaterialExpressionTextureSampleParameter2D>());
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> SampleCube(NewObject<DMaterialExpressionTextureSampleParameterCube>());
			DMaterialExpressionTextureParameter* Sample = bCube
				? static_cast<DMaterialExpressionTextureParameter*>(SampleCube.Get()) : Sample2D.Get();
			Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Displacement"};
			Sample->DefaultValue = (bCube ? FMaterialParameterValue::MakeTextureCube(Cube.Get())
				: FMaterialParameterValue::MakeTexture(Texture.Get())).GetTexture();
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
			Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"};
			Sample2D->ReadMode = SampleCube->ReadMode = EMaterialTextureReadMode::Level;
			if (bCube) SampleCube->MipValue = {Mip.Get()};
			else Sample2D->MipValue = {Mip.Get()};
			TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
			Time->Id = FGuid::NewGuid();
			TStrongObjectPtr<DMaterialExpressionMultiply> Animated(NewObject<DMaterialExpressionMultiply>());
			Animated->Id = FGuid::NewGuid();
			Animated->A = {Sample,1}; Animated->B = {Time.Get()};
			TStrongObjectPtr<DMaterialExpressionMultiply> Offset(NewObject<DMaterialExpressionMultiply>());
			Offset->Id = FGuid::NewGuid();
			Offset->A = {Animated.Get()}; Offset->ConstB = .25f;
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {Offset.Get()};
			FMaterialStaticProperties Properties; Properties.bTwoSided = true;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,5>{Sample,Mip.Get(),Time.Get(),Animated.Get(),Offset.Get()}, Outputs));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			for (const auto& Diagnostic : Material->GetMaterialResourceDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady());
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
			ASSERT_TRUE(Instance);
			Tests::FMaterialPreviewWorld Preview;
			ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Instance.Get()));
			auto* Scene = Preview.World->GetRenderScene();
			auto* Depth = GetBufferVisualizationData().GetMaterial("DeviceDepth");
			ASSERT_TRUE(Depth);
			Depth->CacheResourceShadersForRendering(Scene->GetFeatureLevel(), EMaterialShaderPrecompileMode::Synchronous);
			ASSERT_TRUE(Depth->GetMaterialResourceStatus().IsReady());
			for (const uint32 Level : {0u,1u})
			for (const double T : {0.,1.})
			{
				SCOPED_TRACE(std::format("mip {} time {}", Level, T));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				View.MaterialTimeSeconds = T;
				ASSERT_TRUE(GetBufferVisualizationData().SetVisualizationTarget(View.Settings, "DeviceDepth"));
				FByteBuffer Pixels;
				ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View,
					FRHITextureCreateDesc::Create2D("VertexDisplacement", 96, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), &Pixels),
					ERenderViewResult::Success);
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				// Device depth 0.75 or 0.5 encoded in the final sRGB image.
				const int Expected = Level == 0 && T == 1. ? 225 : 188;
				for (const uint32 X : {44u, 46u, 48u, 50u})
					EXPECT_NEAR(std::to_integer<int>(Pixels[(48 * 96 + X) * 4]), Expected, 1) << "pixel " << X;
			}
		}
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, LitMaterialOverridesChangeAndRestoreTheImage)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	for (const auto Property : {EMaterialProperty::MP_Specular, EMaterialProperty::MP_ClearCoat, EMaterialProperty::MP_EmissiveColor})
	{
		SCOPED_TRACE(static_cast<int>(Property));
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialStaticProperties Properties;
		Properties.bTwoSided = true;
		if (Property == EMaterialProperty::MP_ClearCoat) Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Value(NewObject<DMaterialExpressionScalarParameter>());
		Value->Id = FGuid::NewGuid();
		Value->Metadata = {.Id = FGuid::NewGuid(), .Name = "Amount"};
		Value->DefaultValue = 0.f;
		FMaterialRootInputs Root;
		Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
		Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
		Root.Get(Property) = {Value.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Value.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Root));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady());
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Instance);
		Tests::FMaterialPreviewWorld Preview;
		ASSERT_NO_FATAL_FAILURE(Preview.Initialize(Renderer, Instance.Get()));
		auto* Scene = Preview.World->GetRenderScene();
		auto* Sun = Preview.World->SpawnActor<ADirectionalLightActor>();
		ASSERT_TRUE(Sun);
		Sun->GetLightComponent()->SetCastShadows(false);
		Preview.World->SendAllEndOfFrameUpdates();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.ViewLocation = {0, 0, 2};
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		const auto Capture = [&](FByteBuffer& Pixels) {
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("LitMaterial", 96, 96, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), &Pixels),
				ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
		};
		FByteBuffer Original, Changed, Restored;
		ASSERT_NO_FATAL_FAILURE(Capture(Original));
		ASSERT_TRUE(Instance->SetScalarParameterValue("Amount", 1.f));
		ASSERT_NO_FATAL_FAILURE(Capture(Changed));
		EXPECT_NE(Original, Changed);
		ASSERT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Amount"}));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_EQ(Original, Restored);
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

namespace
{
	struct FInspectionScene
	{
		Durin::TStrongObjectPtr<Durin::DWorld> World;
		Durin::FSceneInterface* Scene = nullptr;
		Durin::DStaticMeshComponent* Right = nullptr;

		void Init(Durin::FRendererModule& Renderer)
		{
			using namespace Durin;
			FModuleManager::Get().LoadModuleChecked("MeshBuilder");
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Models/Box.Box", Path));
			auto* Box = LoadObject<DStaticMesh>(Path);
			ASSERT_TRUE(Box);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Box);
			World.Reset(NewObject<DWorld>());
			ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			Scene = World->GetRenderScene();
			ASSERT_TRUE(Scene);
			for (double X : {-0.45, 0.45})
			{
				auto* Actor = World->SpawnActor<AStaticMeshActor>();
				ASSERT_TRUE(Actor);
				auto* Mesh = Actor->GetStaticMeshComponent();
				Mesh->SetStaticMesh(Box);
				ASSERT_TRUE(Mesh->SetMaterial(DMaterial::GetDefaultMaterial()));
				const auto Bounds = Mesh->GetLocalBounds();
				const auto Extent = Bounds.GetExtent();
				ASSERT_TRUE(Extent.x > 0 && Extent.y > 0 && Extent.z > 0);
				FTransform Transform;
				Transform.Scale3D = FVector3(.3, .6, .1) / Extent;
				Transform.Translation = FVector3(X, 0., .4) - Bounds.GetCenter() * Transform.Scale3D;
				ASSERT_TRUE(Actor->SetActorTransform(Transform));
				if (X > 0) Right = Mesh;
			}
			FAssetCompilingManager::Get().FinishAllCompilation();
			World->SendAllEndOfFrameUpdates();
		}

		~FInspectionScene()
		{
			if (World) World->CleanupWorld();
		}
	};
}

TEST_F(FMaterialRenderingVulkanTests, ProjectVisualizationSurvivesPackageAndCatalogReload)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("VisualizationProject");
	Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	auto Mounts = FMountPaths::GetRegisteredMountPoints();
	Mounts.push_back({.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Materials;
	ASSERT_TRUE(Materials.InitDefaultMaterials());
	Tests::FVisualizationProject Project;
	ASSERT_NO_FATAL_FAILURE(Project.Create(Root));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto& Data = GetBufferVisualizationData();
	struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
	FInspectionScene Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init(Rendering->GetRenderer()));
	auto& Renderer = Rendering->GetRenderer();
	ASSERT_NO_FATAL_FAILURE(Tests::Inspection::VerifyProject(Renderer, *Fixture.Scene));
	auto* Before = Data.GetMaterial("SurfaceMix");
	ASSERT_TRUE(Before);
	FPackageReloadRequest Request{.Packages = {Before->GetPackage()}};
	ASSERT_TRUE(ReloadPackages(Request).Wait().Succeeded());
	ASSERT_TRUE(Data.GetMaterial("M_Mix"));
	ASSERT_NO_FATAL_FAILURE(Tests::Inspection::VerifyProject(Renderer, *Fixture.Scene));
	Project.Write("Engine.BufferVisualizationMaterials: []");
	EXPECT_FALSE(Data.Reload());
	EXPECT_TRUE(Data.GetMaterial("SurfaceMix"));
	Project.Write("r.ForceDebugViewModes: 2");
	EXPECT_FALSE(Data.Reload());
	EXPECT_FALSE(Data.GetMaterial("Specular"));
	Project.Write("Engine.BufferVisualizationMaterials: {}");
	ASSERT_TRUE(Data.Reload());
	EXPECT_FALSE(Data.GetMaterial("SurfaceMix"));
	EXPECT_TRUE(Data.GetMaterial("Specular"));
	Data.Shutdown();
	EXPECT_FALSE(Data.IsInitialized());
	EXPECT_FALSE(Data.GetMaterial("Specular"));
}

// Reference for two 2x reductions of a 64x64 sRGB image in display-linear space.
static float FilterTileChannel(const Durin::FByteBuffer& Pixels, int X, int Y, int C)
{
	float Sum = 0;
	for (int J = 0; J < 4; ++J)
		for (int I = 0; I < 4; ++I)
		{
			const float V = std::to_integer<int>(Pixels[((4*Y+J)*64 + 4*X+I)*4+C]) / 255.f;
			Sum += V <= .04045f ? V / 12.92f : std::pow((V+.055f)/1.055f, 2.4f);
		}
	const float V = Sum / 16;
	return V <= .0031308f ? V*12.92f : 1.055f*std::pow(V, 1.f/2.4f)-.055f;
}

TEST_F(FMaterialRenderingVulkanTests, BufferVisualizationPreservesDataAcrossDisplayChanges)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup
	{
		~FCleanup() { GetBufferVisualizationData().Shutdown(); }
	} Cleanup;
	ASSERT_TRUE(Data.Initialize());
	FInspectionScene Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init(Rendering->GetRenderer()));
	const auto Level = Fixture.Scene->GetFeatureLevel();
	for (const auto* Name : {"Specular", "GeometricNormal", "ShadingModel", "SceneDepthWorldUnits",
		"DeviceDepth", "SceneColor", "PreTonemapHDRColor", "PostTonemapHDRColor", "FinalImage", "AmbientOcclusion"})
	{
		SCOPED_TRACE(Name);
		auto* Material = Data.GetMaterial(Name);
		ASSERT_TRUE(Material);
		Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
		for (const auto& Diagnostic : Material->GetMaterialResourceDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
		ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady());
	}
	auto View = Tests::Inspection::MakeView(64, 64);
	View.MaterialTimeSeconds = 0;
	auto& Renderer = Rendering->GetRenderer();
	const auto Capture = [&](const char* Name, FByteBuffer& Out) {
		SCOPED_TRACE(Name);
		if (*Name) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Name)); }
		else View.Settings.bVisualizeBuffer = false;
		const auto Size = View.UnconstrainedViewRect.Width;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Fixture.Scene, View,
			Tests::Inspection::TargetDesc(Size, Size), &Out), ERenderViewResult::Success);
		ASSERT_EQ(Out.size(), Size * Size * 4u);
	};
	FByteBuffer Linear, Device, FarLinear, FarDevice;
	View.NearClipDistance = 0;
	View.FarClipDistance = 1;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", Linear));
	ASSERT_NO_FATAL_FAILURE(Capture("DeviceDepth", Device));
	View.FarClipDistance = 2;
	View.ProjectionMatrix[2][2] = -.5;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", FarLinear));
	ASSERT_NO_FATAL_FAILURE(Capture("DeviceDepth", FarDevice));
	EXPECT_EQ(Linear, FarLinear);
	EXPECT_EQ(Linear, Device);
	EXPECT_NE(Device, FarDevice);
	size_t Receivers = 0;
	for (size_t I = 0; I < Linear.size(); I += 4)
	{
		if (Linear[I] == std::byte{})
		{
			ASSERT_EQ(FarDevice[I], std::byte{});
			continue;
		}
		++Receivers;
		ASSERT_NEAR(std::to_integer<int>(Linear[I]), 188, 1);
		ASSERT_NEAR(std::to_integer<int>(FarDevice[I]), 225, 1);
	}
	EXPECT_GT(Receivers, 0u);
	EXPECT_LT(Receivers, 64u * 64u);

	// Sample the right triangle at x = 0.45, forward distance 0.5, across the horizon.
	const auto OriginalView = View;
	View.ViewMatrix = FMatrix({0, 1, 0, 0}, {0, 0, -1, 0}, {1, 0, 0, 0}, {0, 0, 0, 1});
	View.NearClipDistance = .1;
	View.FarClipDistance = 100;
	ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(90., 1., .1, 100., View.ProjectionMatrix));
	FByteBuffer Perspective;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", Perspective));
	for (int Y : {16, 31, 32, 47})
		ASSERT_NEAR(std::to_integer<int>(Perspective[(Y * 64 + 60) * 4]), 188, 1);
	View = OriginalView;

	FByteBuffer Specular, Model, Normal;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Specular));
	ASSERT_NO_FATAL_FAILURE(Capture("ShadingModel", Model));
	ASSERT_NO_FATAL_FAILURE(Capture("GeometricNormal", Normal));
	for (size_t I = 0; I < Linear.size(); I += 4)
	{
		const bool Lit = Linear[I] != std::byte{};
		ASSERT_NEAR(std::to_integer<int>(Specular[I]), Lit ? 188 : 0, 1);
		ASSERT_EQ(Model[I], std::byte{});
		ASSERT_EQ(std::to_integer<int>(Model[I+1]), Lit ? 255 : 0);
		ASSERT_EQ(Model[I+2], std::byte{});
		ASSERT_NEAR(std::to_integer<int>(Normal[I]), 188, 2);
		ASSERT_NEAR(std::to_integer<int>(Normal[I+1]), 188, 2);
	}

	TStrongObjectPtr<DMaterial> Chart(NewObject<DMaterial>());
	Chart->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialStaticProperties Properties;
	Properties.bTwoSided = true;
	Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
	ASSERT_TRUE(Chart->SetStaticProperties(Properties));
	FMaterialRootInputs Root;
	Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.25f, .4f, .6f});
	Root.Get(EMaterialProperty::MP_Specular).SetConstant({.25f});
	Root.Get(EMaterialProperty::MP_ClearCoat).SetConstant({.5f});
	ASSERT_TRUE(Chart->SetMaterialExpressions({}, Root));
	ASSERT_TRUE(RequestMaterialRecompile(*Chart));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Chart);
	ASSERT_TRUE(Chart->GetMaterialResourceStatus().IsReady());
	ASSERT_TRUE(Fixture.Right->SetMaterial(Chart.Get()));
	Fixture.World->SendAllEndOfFrameUpdates();
	ASSERT_NO_FATAL_FAILURE(Capture("ShadingModel", Model));
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Specular));
	size_t Coated = 0;
	for (size_t I = 0; I < Model.size(); I += 4)
	{
		if (Model[I] == std::byte{}) continue;
		++Coated;
		for (size_t C = 0; C < 3; ++C)
		{
			ASSERT_EQ(Model[I+C], std::byte{255});
			ASSERT_NEAR(std::to_integer<int>(Specular[I+C]), 137, 2);
		}
	}
	EXPECT_GT(Coated, 0u);
	EXPECT_LT(Coated, Receivers);

	FByteBuffer Plain, Scene, Pre, Post;
	View.Settings.PostProcess.ExposureEV = -2.f;
	ASSERT_NO_FATAL_FAILURE(Capture("", Plain));
	ASSERT_NO_FATAL_FAILURE(Capture("SceneColor", Scene));
	ASSERT_NO_FATAL_FAILURE(Capture("PreTonemapHDRColor", Pre));
	ASSERT_NO_FATAL_FAILURE(Capture("PostTonemapHDRColor", Post));
	EXPECT_EQ(Scene, Plain);
	EXPECT_EQ(Pre, Plain);
	EXPECT_EQ(Post, Plain);
	FByteBuffer Final;
	ASSERT_NO_FATAL_FAILURE(Capture("M_PP_FinalImage", Final));
	for (size_t I = 0; I < Plain.size(); ++I)
		if (I % 4 != 3) ASSERT_NEAR(std::to_integer<int>(Final[I]), std::to_integer<int>(Plain[I]), 1);

	// Input0 at the first HDR location precedes the production BaseColor effect.
	// Fixed inputs 2 and 3 include that effect, with exactly one display transform.
	auto* BaseColor = Data.GetMaterial("BaseColor");
	ASSERT_TRUE(BaseColor);
	View.Settings.PostProcess.Materials.emplace_back(*BaseColor, Level, EMaterialQualityLevel::High);
	FByteBuffer Processed;
	ASSERT_NO_FATAL_FAILURE(Capture("", Processed));
	ASSERT_NO_FATAL_FAILURE(Capture("SceneColor", Scene));
	ASSERT_NO_FATAL_FAILURE(Capture("PreTonemapHDRColor", Pre));
	ASSERT_NO_FATAL_FAILURE(Capture("PostTonemapHDRColor", Post));
	EXPECT_NE(Plain, Processed);
	EXPECT_EQ(Scene, Plain);
	EXPECT_EQ(Pre, Processed);
	EXPECT_EQ(Post, Processed);

	FByteBuffer Grid;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	EXPECT_NE(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	EXPECT_EQ(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("Specular,SceneColor,PreTonemapHDRColor,PostTonemapHDRColor,"
		"SceneColor,M_PP_Specular,PostTonemapHDRColor,PreTonemapHDRColor,"
		"PreTonemapHDRColor,PostTonemapHDRColor,Specular,SceneColor,"
		"PostTonemapHDRColor,PreTonemapHDRColor,SceneColor,Specular,DeviceDepth");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	const FByteBuffer* Singles[] = {&Specular, &Scene, &Pre, &Post};
	for (int Slot = 0; Slot < 16; ++Slot)
	{
		const auto& Single = *Singles[(Slot / 4) ^ (Slot % 4)];
		for (int Y = 1; Y < 15; ++Y)
			for (int X = 1; X < 15; ++X)
				for (int C = 0; C < 3; ++C)
				{
					const float Expected = FilterTileChannel(Single, X, Y, C);
					const auto Offset = ((Slot/4*16+Y)*64 + Slot%4*16+X)*4+C;
					ASSERT_NEAR(std::to_integer<int>(Grid[Offset]), Expected * 255, 2) << Slot << " " << X << " " << Y;
				}
	}

	View.Settings.PostProcess.ExposureEV = 3.f;
	View.Settings.PostProcess.bEnableFXAA = true;
	View.Settings.PostProcess.bEnableBloom = true;
	View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::ContactShadowContribution;
	View.EditorGrid.bVisible = true;
	FByteBuffer Selected;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected));
	EXPECT_EQ(Selected, Specular);
	View = Tests::Inspection::MakeView(80, 80);
	FByteBuffer Resized, Restored;
	ASSERT_NO_FATAL_FAILURE(Capture("", Resized));
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected));
	EXPECT_NE(Selected, Resized);
	ASSERT_NO_FATAL_FAILURE(Capture("", Restored));
	EXPECT_EQ(Restored, Resized);

	View.Settings.AmbientOcclusion.bEnabled = false;
	FByteBuffer AO;
	ASSERT_NO_FATAL_FAILURE(Capture("AmbientOcclusion", AO));
	EXPECT_TRUE(std::ranges::all_of(AO, [](auto Byte) { return Byte == std::byte{255}; }));
	Data.SetCurrentOverviewMaterialNames("WorldNormal,,,AmbientOcclusion,,,,,WorldNormal");
	View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Classification;
	View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Radiance;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	EXPECT_EQ(View.Settings.DirectionalShadow.DiagnosticMode, EDirectionalShadowDiagnosticMode::Classification);
	EXPECT_EQ(View.Settings.VolumetricCloud.DebugMode, EVolumetricCloudDebugMode::Radiance);
	for (int Y = 1; Y < 19; ++Y)
		for (int X = 1; X < 19; ++X)
		{
			const auto Offset = (Y * 80 + X) * 4;
			ASSERT_EQ(Grid[Offset], Grid[Offset + 40 * 80 * 4]);
			ASSERT_EQ(Grid[Offset + 60 * 4], std::byte{255});
		}
}

TEST_F(FMaterialRenderingVulkanTests, BufferVisualizationResolvesIndependentViews)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup
	{
		~FCleanup() { GetBufferVisualizationData().Shutdown(); }
	} Cleanup;
	ASSERT_TRUE(Data.Initialize());
	struct FIterator
	{
		std::vector<FName> Names;
		void ProcessValue(FName Name, DMaterialInterface*, const std::string&) { Names.push_back(Name); }
	} Iterator;
	Data.IterateOverAvailableMaterials(Iterator);
	EXPECT_EQ(Iterator.Names, (std::vector<FName>{"BaseColor", "WorldNormal", "Roughness", "Metallic", "SceneDepth", "MaterialAO",
		"Specular", "GeometricNormal", "ShadingModel", "SceneDepthWorldUnits", "DeviceDepth", "SceneColor",
		"PreTonemapHDRColor", "PostTonemapHDRColor", "FinalImage", "AmbientOcclusion"}));
	ASSERT_EQ(Data.GetOverviewMaterials().size(), 16u);
	EXPECT_EQ(Data.GetOverviewMaterials()[9], FName("AmbientOcclusion"));
	EXPECT_EQ(Data.GetOverviewMaterials()[12], FName("SceneDepth"));
	EXPECT_EQ(Data.GetMaterialDisplayName("M_PP_WorldNormal"), "World Normal");
	EXPECT_TRUE(Data.GetRecord("WorldNormal")->bEnableOnMobile);
	EXPECT_FALSE(Data.GetRecord("WorldNormal")->bApplyAutoExposure);
	EXPECT_EQ(Data.GetRecord("SceneDepth")->InspectionTarget, FName("SceneDepthWorldUnits"));
	EXPECT_EQ(Data.GetRecord("M_PP_WorldNormal")->DecodePixel({0.f, .5f, 1.f, .25f}), FVector4f(-1, 0, 1, .25f));

	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse(R"(
Engine.BufferVisualizationMaterials:
  Test: {Material: /Engine/BufferVisualization/M_PP_BaseColor.M_PP_BaseColor, ApplyAutoExposure: true, EnableOnMobile: false}
  Test: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Alias: {Material: /Engine/BufferVisualization/M_PP_BaseColor.M_PP_BaseColor}
  M_PP_BaseColor: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Overview: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Hidden: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic, Display: false}
  Gated: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic, Display: r.ShowTest}
  Surface: {Material: /Engine/Materials/DefaultMaterial.DefaultMaterial}
r.ShowTest: false
)"));
	FBufferVisualizationData Local;
	ASSERT_TRUE(Local.Initialize(Config.GetRootView()));
	ASSERT_TRUE(Local.GetMaterial("Test"));
	EXPECT_TRUE(Local.GetRecord("Test")->bApplyAutoExposure);
	EXPECT_EQ(Local.GetRecord("Test")->InspectionTarget, FName("Test"));
	EXPECT_TRUE(Local.GetRecord("Test")->Units.empty());
	EXPECT_EQ(Local.GetRecord("Test")->DecodePixel({0.f, .5f, 1.f, .25f}), FVector4f(0, .5f, 1, .25f));
	EXPECT_FALSE(Local.GetRecord("Test")->bEnableOnMobile);
	Iterator.Names.clear();
	Local.IterateOverAvailableMaterials(Iterator);
	ASSERT_FALSE(Iterator.Names.empty());
	EXPECT_EQ(Iterator.Names.front(), FName("Test"));
	EXPECT_EQ(std::ranges::count_if(Iterator.Names, [&](FName Name) { return Local.GetMaterial(Name) != nullptr; }), 1);

	FInspectionScene Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init(Rendering->GetRenderer()));
	// These captures use additional materials beyond the fixture's inspection set.
	for (const auto* Name : {"PreTonemapHDRColor", "PostTonemapHDRColor", "SceneDepthWorldUnits", "SceneColor", "Specular"})
	{
		auto* Material = Data.GetMaterial(Name);
		ASSERT_TRUE(Material) << Name;
		Material->CacheResourceShadersForRendering(Fixture.Scene->GetFeatureLevel(), EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Material->GetMaterialResourceStatus().IsReady()) << Name;
	}
	FSceneView Snapshot;
	Snapshot.FeatureLevel = Fixture.Scene->GetFeatureLevel();
	Snapshot.MaterialQualityOverride = EMaterialQualityLevel::High;
	ASSERT_TRUE(Data.SetVisualizationTarget(Snapshot.Settings, "Overview"));
	Snapshot.ConfigureBufferVisualizationSettings();
	Data.SetCurrentOverviewMaterialNames(" SceneDepth, ,M_PP_WorldNormal");
	const auto& Visualization = Snapshot.GetBufferVisualizationSettings();
	ASSERT_EQ(Visualization.OverviewSlotCount, 16u);
	ASSERT_GE(Visualization.Materials.size(), 4u);
	EXPECT_EQ(Visualization.Materials[3].Name, FName("WorldNormal"));
	EXPECT_EQ(Visualization.Materials[3].OverviewSlots, std::vector<size_t>{3});
	EXPECT_EQ(Visualization.Materials.size(), 11u);
	Snapshot.ConfigureBufferVisualizationSettings();
	ASSERT_EQ(Visualization.OverviewSlotCount, 3u);
	ASSERT_EQ(Visualization.Materials.size(), 2u);
	EXPECT_EQ(Visualization.Materials[0].OverviewSlots, std::vector<size_t>{0});
	EXPECT_EQ(Visualization.Materials[1].OverviewSlots, std::vector<size_t>{2});
	Snapshot.Settings.CurrentBufferVisualizationMode = "Retired";
	Snapshot.ConfigureBufferVisualizationSettings();
	EXPECT_FALSE(Snapshot.Settings.bVisualizeBuffer);
	EXPECT_TRUE(Visualization.Materials.empty());
	EXPECT_EQ(Visualization.OverviewSlotCount, 0u);

	auto& Renderer = Rendering->GetRenderer();
	struct FResult
	{
		FByteBuffer Image;
		uint64 Frame = 0;
	};
	const auto Render = [&](bool Left, bool Right, FResult& Out, bool Overview = false,
		std::shared_ptr<FBufferVisualizationCapture> Capture = {}, uint32 Size = 64, FVector2f Range = {0, 1},
		const char* RightTarget = " SceneDepth ", float EV = 0.f) {
		FSceneViewFamily Family;
		Family.Scene = Fixture.Scene;
		for (int I = 0; I < 2; ++I)
		{
			auto Eye = Overview ? Tests::Inspection::MakeView(Size - 1, Size - 3) : Tests::Inspection::MakeView(Size, Size);
			Eye.ViewFamily = &Family;
			Eye.UnconstrainedViewRect.X = I * Size;
			Eye.MaterialTimeSeconds = 0;
			ASSERT_TRUE(Data.SetVisualizationTarget(Eye.Settings, Overview ? "Overview" : I ? RightTarget : "M_PP_WorldNormal"));
			EXPECT_FALSE(Data.SetVisualizationTarget(Eye.Settings, "Missing"));
			Eye.Settings.bVisualizeBuffer = I ? Right : Left;
			if (I)
			{
				Eye.Settings.BufferCapture = Capture;
				Eye.Settings.BufferVisualizationRange = Range;
				Eye.Settings.PostProcess.ExposureEV = EV;
			}
			AddSceneView(std::move(Eye));
		}
		for (auto& View : Family.GetViews()) View.ResolvePostProcessMaterials_GameThread();
		EnqueueRenderCommand("InspectViewPair", [&](FRHICommandListImmediate& Commands) {
			auto Target = GDynamicRHI->RHICreateTexture(Commands, Tests::Inspection::TargetDesc(2 * Size, Size));
			ASSERT_TRUE(Target);
			Family.GetViews().back().Settings.BufferCapture.reset();
			ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Family, Target));
			Family.GetViews().back().Settings.BufferCapture = Capture;
			FGeometryQualificationFrame Frame(Commands);
			Out.Frame = GRenderFrameCounterRenderThread;
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
			ASSERT_EQ(Result.Result, ERenderViewResult::Success);
			ReadGeometryColor(Commands, Target, Out.Image);
		});
		FlushRenderingCommands();
		ASSERT_EQ(Out.Image.size(), 2u * Size * Size * 4);
	};
	FResult Plain, Both, Single, Restored;
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Plain));
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Both));
	ASSERT_NO_FATAL_FAILURE(Render(true, false, Single));
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Restored));
	EXPECT_EQ(Plain.Image, Restored.Image);
	EXPECT_NE(Plain.Image, Single.Image);
	EXPECT_NE(Both.Image, Single.Image);
	bool SawSurface = false;
	for (size_t I = 0; I < Single.Image.size(); ++I)
	{
		const bool Left = I % 512 < 256;
		ASSERT_EQ(Single.Image[I], (Left ? Both : Plain).Image[I]) << I;
		if (I % 4 == 3) continue;
		const int Value = std::to_integer<uint8>(Both.Image[I]);
		// Background normals encode 0.5. Surface depth encodes 0.5 / 100 in sRGB.
		if (Left && I < 256) ASSERT_NEAR(Value, 188, 1);
		if (!Left && Value)
		{
			ASSERT_NEAR(Value, 16, 1);
			SawSurface = true;
		}
	}
	EXPECT_TRUE(SawSurface);

	// Both views use identical input with different origins. Compare every tile and gap.
	Data.SetCurrentOverviewMaterialNames("WorldNormal,,,,,,,,,,,,,,,WorldNormal");
	FResult Pair, RightOnly;
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Pair, true));
	ASSERT_NO_FATAL_FAILURE(Render(false, true, RightOnly, true));
	EXPECT_NE(Pair.Image, RightOnly.Image);
	for (int Y = 0; Y < 61; ++Y)
		for (int X = 0; X < 63*4; ++X)
		{
			const auto Offset = Y*512 + X;
			ASSERT_EQ(Pair.Image[Offset], Pair.Image[Offset+256]) << X << " " << Y;
			ASSERT_EQ(Pair.Image[Offset+256], RightOnly.Image[Offset+256]);
		}

	using Tests::Inspection::Wait;
	FResult Adjusted;
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Adjusted, true, {}, 64, {.5f, 1.f}));
	EXPECT_NE(Adjusted.Image, Pair.Image);
	for (uint32 Y = 0; Y < 64; ++Y)
		EXPECT_EQ(std::memcmp(Adjusted.Image.data() + Y * 512, Pair.Image.data() + Y * 512, 256), 0);
	FBufferCaptureRequest Request{.Targets = {"WorldNormal", "SceneDepthWorldUnits", "M_PP_WorldNormal"}};
	auto Raw = std::make_shared<FBufferVisualizationCapture>(Request);
	FResult Captured;
	auto Tone = std::make_shared<FBufferVisualizationCapture>(
		FBufferCaptureRequest{.Targets = {"PreTonemapHDRColor", "PostTonemapHDRColor"}});
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, false, Tone));
	ASSERT_EQ(Wait(Tone), EBufferCaptureState::Complete) << Tone->GetResult().Error;
	EXPECT_EQ(Plain.Image, Captured.Image);
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Captured, true, Raw));
	ASSERT_EQ(Wait(Raw), EBufferCaptureState::Complete) << Raw->GetResult().Error;
	const auto& Batch = Raw->GetResult();
	ASSERT_EQ(Batch.Images.size(), 3u);
	EXPECT_EQ(Batch.Frame, Captured.Frame);
	EXPECT_EQ(Batch.ViewIndex, 1u);
	EXPECT_EQ(Captured.Image, Pair.Image);
	EXPECT_EQ(Batch.Width, 63u);
	EXPECT_EQ(Batch.Height, 61u);
	EXPECT_EQ(Batch.Images[0].Name, FName("WorldNormal"));
	EXPECT_EQ(Batch.Images[1].Name, FName("SceneDepthWorldUnits"));
	EXPECT_EQ(Batch.Images[2].Name, Batch.Images[0].Name);
	EXPECT_EQ(Batch.Images[0].Pixels, Batch.Images[2].Pixels);
	ASSERT_EQ(Batch.Images[1].Pixels.size(), 63u * 61 * 16);
	const auto Read = [](const FByteBuffer& Data, size_t Offset) {
		float Value;
		std::memcpy(&Value, Data.data() + Offset * 16, sizeof(Value));
		return Value;
	};
	EXPECT_FLOAT_EQ(Read(Batch.Images[0].Pixels, 0), .5f);
	size_t Hit = 0;
	while (Hit < 63 * 61 && Read(Batch.Images[1].Pixels, Hit) == 0.f) ++Hit;
	ASSERT_LT(Hit, 63 * 61);
	EXPECT_NEAR(Read(Batch.Images[1].Pixels, Hit), .5f, .001f);
	Request.Pixel = FIntPoint{int32(Hit % 63), int32(Hit / 63)};
	auto Pixel = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Pixel));
	ASSERT_EQ(Wait(Pixel), EBufferCaptureState::Complete) << Pixel->GetResult().Error;
	ASSERT_EQ(Pixel->GetResult().Images[1].Pixels.size(), 16u);
	EXPECT_FLOAT_EQ(Read(Pixel->GetResult().Images[1].Pixels, 0), Read(Batch.Images[1].Pixels, Hit));
	Request.Pixel.reset();
	Request.Directory = std::filesystem::current_path() / "BufferVisualization";
	Request.Output = EBufferCaptureOutput::PNG;
	auto PNG = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, PNG));
	ASSERT_EQ(Wait(PNG), EBufferCaptureState::Complete) << PNG->GetResult().Error;
	const auto File = PNG->GetResult().Images.front().File;
	auto Decoded = Image::DecodeImageFromFile(File.string());
	ASSERT_TRUE(Decoded);
	EXPECT_EQ(Decoded->Width, 63u);
	EXPECT_NEAR(std::to_integer<int>(Decoded->Pixels[0]), 188, 1);
	// Compare the right view at full resolution with the first tile and its PNG.
	Data.SetCurrentOverviewMaterialNames("SceneColor,,M_PP_SceneColor");
	for (float EV : {-2.f, 3.f})
	{
		const FVector2f Range{0.f, 2.f};
		auto Export = Request;
		Export.Targets = {"M_PP_SceneColor", "Specular", "SceneColor"};
		auto Images = std::make_shared<FBufferVisualizationCapture>(Export);
		FResult SingleColor, Tiles;
		ASSERT_NO_FATAL_FAILURE(Render(false, true, SingleColor, false, {}, 64, Range, "SceneColor", EV));
		ASSERT_NO_FATAL_FAILURE(Render(false, true, Tiles, false, Images, 64, Range, "Overview", EV));
		ASSERT_EQ(Wait(Images), EBufferCaptureState::Complete) << Images->GetResult().Error;
		auto Color = Image::DecodeImageFromFile(Images->GetResult().Images.front().File.string());
		ASSERT_TRUE(Color);
		ASSERT_EQ(Color->Pixels.size(), 64u * 64 * 4);
		for (int Y = 0; Y < 64; ++Y)
			for (int X = 0; X < 64; ++X)
				for (int C = 0; C < 3; ++C)
					ASSERT_NEAR(std::to_integer<int>(Color->Pixels[(Y*64+X)*4+C]),
						std::to_integer<int>(SingleColor.Image[(Y*128+64+X)*4+C]), 2);
		for (int Y = 1; Y < 15; ++Y)
			for (int X = 1; X < 15; ++X)
				for (int C = 0; C < 3; ++C)
				{
					const auto Offset = (Y*128+64+X)*4+C;
					EXPECT_EQ(Tiles.Image[Offset], Tiles.Image[Offset+32*4]);
					const float Expected = FilterTileChannel(Color->Pixels, X, Y, C);
					ASSERT_NEAR(std::to_integer<int>(Tiles.Image[Offset]), Expected * 255, 2);
				}
	}
	Request.Output = EBufferCaptureOutput::LinearPFM;
	auto Linear = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Linear));
	ASSERT_EQ(Wait(Linear), EBufferCaptureState::Complete) << Linear->GetResult().Error;
	const auto PFM = FFileHelper::LoadFileToArray(Linear->GetResult().Images[1].File);
	ASSERT_TRUE(PFM);
	EXPECT_EQ(PFM->size(), 63u * 61 * 12 + std::string_view("PF\n63 61\n-1.0\n").size());
	Request.Directory = File;
	auto Failed = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Failed));
	EXPECT_EQ(Wait(Failed), EBufferCaptureState::Failed);
	EXPECT_FALSE(Failed->GetResult().Error.empty());
	auto Canceled = std::make_shared<FBufferVisualizationCapture>(Request);
	Canceled->Begin({.Width = 1, .Height = 1, .Images = {{FName("WorldNormal")}}});
	Canceled->Cancel();
	Canceled->Receive({0}, FByteBuffer(16));
	EXPECT_EQ(Canceled->GetState(), EBufferCaptureState::Canceled);

	// An invalid submission must not leave the caller waiting for a future frame.
	auto Rejected = std::make_shared<FBufferVisualizationCapture>(Request);
	FSceneViewFamily InvalidFamily;
	auto InvalidView = Tests::Inspection::MakeView(64, 64);
	InvalidView.ViewFamily = &InvalidFamily;
	InvalidView.Settings.BufferCapture = Rejected;
	AddSceneView(std::move(InvalidView));
	EnqueueRenderCommand("RejectCapture", [&](FRHICommandListImmediate& Commands) {
		(void)Renderer.RenderViewFamily_RenderThread(Commands, InvalidFamily, nullptr);
	});
	FlushRenderingCommands();
	EXPECT_EQ(Rejected->GetState(), EBufferCaptureState::Failed);

	// More slots than a UI grid still issue only two unique material readbacks.
	Request.Output = EBufferCaptureOutput::Pipe;
	Request.Targets.resize(17, "WorldNormal");
	auto Large = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, false, Large, 384));
	ASSERT_EQ(Wait(Large), EBufferCaptureState::Complete) << Large->GetResult().Error;
	const auto& Images = Large->GetResult().Images;
	ASSERT_EQ(Images.size(), 17u);
	ASSERT_EQ(Images.front().Pixels.size(), 384u * 384u * 16);
	EXPECT_EQ(Images.front().Pixels, Images.back().Pixels);
	EXPECT_FLOAT_EQ(Read(Images.back().Pixels, 0), .5f);
}

TEST_F(FMaterialRenderingVulkanTests, CameraAndVolumeMaterialsFadeWithDistance)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	ASSERT_TRUE(World->InitWorld({.Renderer = &Rendering->GetRenderer()}));
	TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Parent.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Parent);
	FPostProcessSettings Camera;
	for (int I = 0; I < 2; ++I)
	{
		auto* Local = World->SpawnActor<APostProcessVolume>();
		ASSERT_TRUE(Local);
		ASSERT_TRUE(Local->GetBox()->SetBoxHalfExtent({1., 1., 1.}));
		Local->SetPriority(float(I));
		auto* Layer = NewObject<DMaterialInstanceConstant>();
		ASSERT_TRUE(Layer->SetParentEditorOnly(Parent.Get()));
		ASSERT_TRUE(Layer->SetVectorParameterValue("Tint", FVector3(I == 0, I == 1, 0)));
		auto* Instance = DMaterialInstanceDynamic::Create(Layer);
		ASSERT_TRUE(Instance);
		ASSERT_TRUE(Instance->SetScalarParameterValue("Amount", 1.f));
		Local->AddOrUpdateBlendable(Instance, I ? .5f : .25f);
		if (!I) Camera.AddBlendable(Instance, .25f);
	}
	ASSERT_NO_FATAL_FAILURE(Tests::VerifyVolumeTrack(Rendering->GetRenderer(), *World, Camera));
	auto Properties = Parent->GetStaticProperties();
	Properties.bIsBlendable = false;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	ASSERT_NO_FATAL_FAILURE(Tests::VerifyVolumeTrack(Rendering->GetRenderer(), *World, Camera));
	World->CleanupWorld();
}
