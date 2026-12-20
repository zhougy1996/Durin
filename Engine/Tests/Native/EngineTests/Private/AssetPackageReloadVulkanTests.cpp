#include "EngineTestEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Modules/ModuleManager.h"
#include "Tasks/TaskScheduler.h"
#include "Misc/UnifiedError.h"
#include "Asset/Load.h"
#include "Asset/PackageReload.h"
#include "NativePackageUnloadTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Scan.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "Asset/AssetCompilingManager.h"
#include "Actors/VolumetricCloudActor.h"
#include "Actors/DirectionalLightActor.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "DynamicRHI.h"
#include "Toolkits/AssetEditorSession.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Image/ImageEncoder.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialRenderProxy.h"
#include "RenderResource.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "../../SceneViewWarmup.h"
#include "SceneViewProjection.h"
#include "SceneTestAccess.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TAssetBuildTestEnvironments<FGameThreadTaskEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
namespace
{
// Owns the production scene while the fixture drives offscreen frames.
class FReloadSceneEngine final : public DEngine
{
public:
    FReloadSceneEngine() : DEngine(FObjectInitializer::Get()) {}
    auto InstallScene(FScenePtr Scene) -> FScene*
    {
        MainScene = std::move(Scene);
        return static_cast<FScene*>(MainScene.get());
    }
    auto ResetScene() -> void { FSceneInterfaceTestAccess::ReleaseScene(MainScene); }
};
		auto BuildViewMatrix(const FVector3& Location, const FVector3& Forward)
			-> FMatrix
		{
			const FVector3 Right = Math::Normalize(
				Math::Cross(FVectorConstants::Up, Forward)
			);
			const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
			FMatrix View(1.0);
			View[0][0] = Forward.x;
			View[1][0] = Forward.y;
			View[2][0] = Forward.z;
			View[3][0] = -Math::Dot(Forward, Location);
			View[0][1] = Right.x;
			View[1][1] = Right.y;
			View[2][1] = Right.z;
			View[3][1] = -Math::Dot(Right, Location);
			View[0][2] = Up.x;
			View[1][2] = Up.y;
			View[2][2] = Up.z;
			View[3][2] = -Math::Dot(Up, Location);
			return View;
		}

		auto MakeSceneCloudView(uint32 Width, uint32 Height) -> FSceneViewInitOptions
		{
			FSceneViewInitOptions View;
			View.ViewLocation = {0.0, 0.0, 2500.0};
			const FVector3 Forward =
				Math::Normalize(FVector3(1.0, 0.0, 0.1));
			View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Forward);
			EXPECT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
				60.0, static_cast<double>(Width) / Height, 0.1, 500000.0,
				View.ProjectionMatrix
			));
			View.UnconstrainedViewRect.Width = Width;
			View.UnconstrainedViewRect.Height = Height;
			View.ClearColor = {0.05f, 0.08f, 0.12f, 1.0f};
			return View;
		}


auto SetDensity(DVolumeTexture& Texture, uint8 Value) -> void
{
	FVolumeTextureSourceData Source{.Width = 2, .Height = 2, .Depth = 2,
		.Format = EVolumeTextureFormat::R8_UNORM};
	ASSERT_TRUE(Source.SetVoxelBytes(FByteBuffer(8, static_cast<std::byte>(Value))));
	auto Prepared = PrepareVolumeTextureSource(Source);
	ASSERT_TRUE(Prepared);
	Texture.SetSource(std::move(*Prepared));
	Texture.PostLoad();
	ASSERT_TRUE(Texture.FinishCachePlatformData());
	FRenderCommandFence ResourceFence;
	ResourceFence.BeginFence();
	ResourceFence.Wait();
	ASSERT_FALSE(Texture.HasPendingRenderResourceInitialization());
}

auto SetWeather(DTexture2D& Texture, uint8 Value) -> void
{
	auto ImageResult1 = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(64, static_cast<std::byte>(Value)));
	ASSERT_TRUE(ImageResult1);
	auto Pixels = std::move(*ImageResult1);
	FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Pixels.GetView(), 4));
	Texture.SetSource(std::move(Source));
	Texture.PostLoad();
	ASSERT_TRUE(Texture.FinishCachePlatformData());
	FRenderCommandFence ResourceFence;
	ResourceFence.BeginFence();
	ResourceFence.Wait();
	ASSERT_FALSE(Texture.HasPendingRenderResourceInitialization());
}

auto SaveEvidence(std::string_view Name, const FByteBuffer& Pixels) -> void
{
	FByteBuffer Png;
	ASSERT_TRUE(Image::EncodeRgba8Png(Pixels, 96, 64, Png));
	std::ofstream File(Testing::GetTestWorkDirectory() / (std::string(Name) + ".png"),
		std::ios::binary);
	File.write(reinterpret_cast<const char*>(Png.data()), static_cast<std::streamsize>(Png.size()));
	ASSERT_TRUE(File.good());
}
}

TEST(FAssetPackageReloadVulkanTests, DiscardRestoresRenderedWeatherAndVolumeFromDisk)
{
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir());
	const auto Root = Testing::CreateTestFixtureDirectory("ReloadSceneAssets");
	Testing::RegisterMountPointForTests("/ReloadScene/", Root.generic_string() + "/");
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("RenderCore");

	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	FReloadSceneEngine Engine;
	FScene* Scene = Engine.InstallScene(Renderer.CreateScene());
	Durin::Testing::FEngineTestEnvironment EngineEnv(&Engine);
	auto* World = NewObject<DWorld>(&Engine, "ReloadWorld");
	TStrongObjectPtr<DWorld> WorldRoot(World);
	ASSERT_TRUE(World->InitWorld());
	ASSERT_TRUE(World->ActivatePersistentLevel());
	Engine.SetWorld(World);
	ASSERT_NE(World->SpawnActor<ADirectionalLightActor>("Sun"), nullptr);
	auto* Actor = World->SpawnActor<AVolumetricCloudActor>("Cloud");
	ASSERT_NE(Actor, nullptr);
	auto* Cloud = Actor->GetVolumetricCloudComponent();
	FPackagePath WeatherPath, VolumePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ReloadScene/Weather", WeatherPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ReloadScene/Volume", VolumePath));
	DTexture2D* Weather = nullptr;
	DVolumeTexture* Volume = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WeatherPath, Weather));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(VolumePath, Volume));
	Weather->Filter = ETextureFilter::Bilinear;
	Weather->AddressX = ETextureAddress::Mirror;
	Weather->AddressY = ETextureAddress::Clamp;
	SetWeather(*Weather, 255);
	SetDensity(*Volume, 220);
	auto* Detail = NewObject<DVolumeTexture>();
	SetDensity(*Detail, 0);
	ASSERT_TRUE(SavePackage(Weather->GetPackage()));
	ASSERT_TRUE(SavePackage(Volume->GetPackage()));
	const auto WeatherIdentity = Weather->GetSource().GetIdentity();
	const auto VolumeIdentity = Volume->GetSource().GetIdentity();
	Cloud->SetWeatherTexture(Weather);
	Cloud->SetBaseDensityTexture(Volume);
	Cloud->SetDetailDensityTexture(Detail);
	Cloud->RegisterComponent();
	FlushRenderingCommands();

	auto Render = [&]() {
		FByteBuffer Pixels;
		ERenderViewResult Result = ERenderViewResult::RendererResourcesUnavailable;
		FTextureRHIRef Output;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		Result = ERenderViewResult::RendererResourcesPending;
		do
		{
			EnqueueRenderCommand("RenderPackageReloadScene", [&](FRHICommandListImmediate& Commands) {
				if (!Output)
					Output = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("ReloadSceneOutput", 96, 64, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::CPUReadback));
				if (!Output) { Result = ERenderViewResult::InvalidOutput; return; }
				++GRenderFrameCounterRenderThread;
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.GetExecutor().SubmitBeginFrame();
				auto View = MakeSceneCloudView(96, 64);
				Result = Durin::Tests::WarmupView(Renderer, Commands, Durin::FSceneViewFamily(Scene, View), Output);
				if (Result == ERenderViewResult::Success)
				{
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
				}
				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		EXPECT_EQ(Result, ERenderViewResult::Success);
		EXPECT_EQ(Pixels.size(), 96u * 64u * 4u);
		return Pixels;
	};
	TStrongObjectPtr<DMaterial> Consumer(NewObject<DMaterial>());
	Consumer->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>(Consumer.Get());
	Sample->Id = FGuid::NewGuid();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Weather"};
	Sample->DefaultValue = FMaterialParameterValue::MakeTexture(Weather).GetTexture();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(Consumer->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Sample}, Outputs));
	ASSERT_TRUE(RequestMaterialRecompile(*Consumer));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Consumer);
	ASSERT_TRUE(Consumer->GetGameThreadShaderMap());
	const auto CheckWeatherBinding = [&] {
		const auto Reference = Weather->GetTextureReferenceRHI();
		const auto* Resource = Weather->GetResource();
		ASSERT_TRUE(Reference && Resource);
		EnqueueRenderCommand("CheckWeatherBinding", [Proxy = Consumer->GetRenderProxy(), Reference, Resource](FRHICommandListImmediate&) {
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
			const auto Bindings = Proxy->GetUniformExpressionCache().Representation.GetResources();
			ASSERT_EQ(Bindings.size(), 1u);
			EXPECT_EQ(Bindings.front().Reference.GetReference(), Reference.GetReference());
			EXPECT_EQ(Bindings.front().Sampler.GetReference(), Resource->GetSamplerStateRHI());
		});
		FlushRenderingCommands();
	};
	const auto Saved = Render();
	ASSERT_NO_FATAL_FAILURE(CheckWeatherBinding());
	SaveEvidence("saved", Saved);
	FAssetEditorSession Session;
	ASSERT_TRUE(Session.Activate(Weather));
	Weather->Filter = ETextureFilter::Nearest;
	Weather->AddressX = Weather->AddressY = ETextureAddress::Wrap;
	SetWeather(*Weather, 0);
	Weather->GetPackage()->MarkDirty();
	const auto EditedWeather = Render();
	ASSERT_NO_FATAL_FAILURE(CheckWeatherBinding());
	EXPECT_NE(EditedWeather, Saved);
	SaveEvidence("weather-edited", EditedWeather);
	// Reject the prepared replacement after upload. The live texture must
	// survive candidate retirement and still support a subsequent reload.
	FPackageReloadRequest Request{.Packages = {Weather->GetPackage()}};
	Request.Budget.MaximumCandidateGpuBytes = 0;
	EXPECT_EQ(ReloadPackages(Request).Wait().Failure, EPackageReloadFailure::BudgetExceeded);
	FlushRenderingCommands();
	ASSERT_EQ(Cloud->GetWeatherTexture(), Weather);
	EXPECT_EQ(Render(), EditedWeather);
	ASSERT_NO_FATAL_FAILURE(CheckWeatherBinding());
	ASSERT_TRUE(Session.Discard(Weather));
	Weather = Cloud->GetWeatherTexture();
	ASSERT_NE(Weather, nullptr);
	EXPECT_EQ(Weather->GetSource().GetIdentity(), WeatherIdentity);
	EXPECT_EQ(Weather->Filter, ETextureFilter::Bilinear);
	EXPECT_EQ(Weather->AddressX, ETextureAddress::Mirror);
	EXPECT_EQ(Weather->AddressY, ETextureAddress::Clamp);
	const auto RestoredWeather = Render();
	ASSERT_NO_FATAL_FAILURE(CheckWeatherBinding());
	EXPECT_EQ(RestoredWeather, Saved);
	SaveEvidence("weather-discarded", RestoredWeather);

	ASSERT_TRUE(Session.Activate(Volume));
	SetDensity(*Volume, 0);
	Volume->GetPackage()->MarkDirty();
	const auto EditedVolume = Render();
	EXPECT_NE(EditedVolume, Saved);
	SaveEvidence("volume-edited", EditedVolume);
	ASSERT_TRUE(Session.Discard(Volume));
	Volume = Cloud->GetBaseDensityTexture();
	ASSERT_NE(Volume, nullptr);
	EXPECT_EQ(Volume->GetSource().GetIdentity(), VolumeIdentity);
	const auto RestoredVolume = Render();
	EXPECT_EQ(RestoredVolume, Saved);
	SaveEvidence("volume-discarded", RestoredVolume);
	ASSERT_TRUE(SavePackage(Weather->GetPackage()));
	ASSERT_TRUE(SavePackage(Volume->GetPackage()));

	Consumer.Reset();
	Cloud->UnregisterComponent();
	Engine.SetWorld(nullptr);
	Engine.ResetScene();
	EngineEnv.Reset();
	WorldRoot.Reset();
	MarkObjectHierarchyAsGarbage(World);
	MarkAsGarbage(Detail);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WeatherPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(VolumePath));
	Weather = nullptr;
	Volume = nullptr;
	{
		auto LoadedValue = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(WeatherPath), Durin::EObjectLoadFlags::NoWarn);
		Weather = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = LoadObject<DVolumeTexture>(Testing::MakePackageLeafAssetObjectPathForTests(VolumePath), Durin::EObjectLoadFlags::NoWarn);
		Volume = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Weather->GetSource().GetIdentity(), WeatherIdentity);
	EXPECT_EQ(Weather->Filter, ETextureFilter::Bilinear);
	EXPECT_EQ(Weather->AddressX, ETextureAddress::Mirror);
	EXPECT_EQ(Weather->AddressY, ETextureAddress::Clamp);
	EXPECT_EQ(Volume->GetSource().GetIdentity(), VolumeIdentity);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(WeatherPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(VolumePath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	FlushRenderingCommands();
}
}
