#include "CoreMinimal.h"
#include "Image/Image.h"
#include "Serialization/SharedByteBuffer.h"
#include "Texture/TextureCube.h"
#include "Tasks/TaskScheduler.h"
#include "Async/AsyncFileHandle.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/PackageSerialization.h"
#include "CoreGlobals.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Math/Operations.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleManager.h"
#include "Texture/TextureCubeBuild.h"

namespace
{
	using namespace Durin;

	constexpr uint32 PanoramaWidth = 512;
	constexpr uint32 PanoramaHeight = 256;
	constexpr uint32 CubeFaceDimension = 128;

	// Preserve the Studio source recipe independently of runtime sky evaluation.
	auto MakeStudioPanorama(bool bNeutral) -> Image::FImageView
	{
		FByteBuffer Pixels(PanoramaWidth * PanoramaHeight * 4 * sizeof(float));
		const auto KeyDirection = Math::Normalize(FVector3f(-0.4f, 0.5f, 0.75f));
		for (uint32 Y = 0; Y < PanoramaHeight; ++Y)
		{
			for (uint32 X = 0; X < PanoramaWidth; ++X)
			{
				const float Longitude = ((float(X) + 0.5f) / float(PanoramaWidth) - 0.5f) * 2.f * Math::Pi<float>();
				const float Latitude = (0.5f - (float(Y) + 0.5f) / float(PanoramaHeight)) * Math::Pi<float>();
				const FVector3f Direction(std::cos(Latitude) * std::cos(Longitude),
					std::cos(Latitude) * std::sin(Longitude), std::sin(Latitude));
				const float Amount = std::clamp(Direction.z * 0.5f + 0.5f, 0.f, 1.f);
				const auto Base = Math::Lerp(FVector3f(.025f, .020f, .018f), FVector3f(.18f, .28f, .50f), Amount);
				const float Key = std::pow(std::clamp(Math::Dot(Direction, KeyDirection), 0.f, 1.f), 256.f);
				const auto StudioColor = Base + 6.f * FVector3f(1, .78f, .55f) * Key;
				// Preserve the studio's luminance and soft directional variation without a color cast.
				const float Luminance = Math::Dot(StudioColor, FVector3f(.2126f, .7152f, .0722f));
				const auto Color = bNeutral ? FVector3f(Luminance, Luminance, Luminance) : StudioColor;
				const float Pixel[]{Color.x, Color.y, Color.z, 1.0f};
				std::memcpy(Pixels.data() + (Y * PanoramaWidth + X) * sizeof(Pixel), Pixel, sizeof(Pixel));
			}
		}
		return {{.Width = PanoramaWidth, .Height = PanoramaHeight,
			.Format = Image::ERawImageFormat::RGBA32F, .GammaSpace = Image::EImageGammaSpace::Linear},
			FSharedByteBuffer::Take(std::move(Pixels))};
	}

	// Drain asset compilation before shutting down its scheduler.
	struct FCompilationCleanup
	{
		~FCompilationCleanup()
		{
			ShutdownAssetCompilingManager();
			ShutdownAssetRuntime();
			if (FModuleManager::Get().IsModuleLoaded("DerivedDataCache"))
				require(FModuleManager::Get().UnloadModule("DerivedDataCache", true));
			ShutdownAsyncFileIOThreadPool();
			ShutdownTaskSystem();
		}
	};
}

auto main(int Count, char** Args) -> int
{
	using namespace Durin;
	const bool bNeutral = Count == 3 && std::string_view(Args[2]) == "--neutral-thumbnail";
	if (Count != 2 && !bNeutral)
	{
		std::cerr << "Usage: StudioCubeGenerate <Engine/Content> [--neutral-thumbnail]\n";
		return 2;
	}
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	FNameInit();
	if (!InitializeTaskScheduler(2) || !InitializeGameThreadTaskExecutor())
		return 1;
	InitializeAssetCompilingManager();
	FCompilationCleanup Cleanup;

	const auto Content = std::filesystem::absolute(Args[1]).lexically_normal();
	std::vector<FMountPoint> Mounts{{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine,
		.Root = Content.parent_path(), .ContentPath = Content.filename(), .bAutoScan = true, .bContentWritable = true}};
	std::string Error;
	if (!FMountPaths::PublishMountRegistry(Mounts, &Error))
	{
		std::cerr << Error;
		return 1;
	}
	InitDObject();
	FModuleManager::Get().LoadModuleChecked("DerivedDataCache");
	if (!InitializeAssetRuntime()) return 1;
	InitializeDObjectClasses();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	if (!RefreshAssetRegistry()) return 1;

	FSoftObjectPath CubeObjectPath;
	const char* AssetName = bNeutral ? "ThumbnailStudioCube" : "DefaultStudioCube";
	const std::string ObjectPath = std::string("/Engine/Renderer/") + AssetName + "." + AssetName;
	const bool ValidPath = FSoftObjectPath::TryCreate(ObjectPath, CubeObjectPath);
	require(ValidPath);
	if (FindPackage(CubeObjectPath.GetPackagePath().GetView())) return 1;
	auto* Package = CreatePackage(CubeObjectPath.GetPackagePath());
	if (!Package) return 1;
	FStaticConstructObjectParameters Construction{DTextureCube::StaticClass(), Package,
		FName(AssetName), sizeof(DTextureCube), EObjectFlags::Public};
	auto* Object = StaticConstructObject(Construction);
	DObjectForceRegistration(Object);
	auto* Cube = Cast<DTextureCube>(Object);
	if (!Cube) return 1;
	Package->MarkDirty();
	Package->MarkAsNewlyCreated();

	const auto Built = Cube->CachePlatformData({.Input = FTextureCubePanoramaBuildInput{MakeStudioPanorama(bNeutral),
		{.FaceDimension = CubeFaceDimension, .Output = ETextureCubeOutput::HDR}}});
	if (!Built)
	{
		std::cerr << FormatTextureBuildOperationError(Built.error());
		return 1;
	}
	const auto Saved = SavePackageDetailed(Package);
	if (!Saved)
	{
		std::cerr << (Saved.Error ? Saved.Error->ToString() : std::string{});
		return 1;
	}
	std::cout << "Generated " << ObjectPath << " (linear RGBA32F, "
		<< CubeFaceDimension << " pixels per face).\n";
	return 0;
}
