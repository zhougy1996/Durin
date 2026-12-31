#include "../StaticMesh/DebugTriangle.h"
#include "NativeCookFixture.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeRHIEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeAssetBuildTestSupport.h"
#include "RHITextureReference.h"
#include "Materials/MaterialInstance.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "RenderResource.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialRenderProxy.h"

#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionIO.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "DObject/DObjectArray.h"
#include "NativeAssetTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Asset/BulkData.h"
#include "Asset/PackageResourceError.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Asset/AssetCompilingManager.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Package.h"
#include "DynamicRHI.h"
#include "Asset/Cook.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "Texture/TextureFactoryTestSupport.h"
#include "Hash/XxHash.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "NativeTestSupport.h"
#include "RendererModule.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RenderingThread.h"
#include "../../../SceneViewWarmup.h"
#include "Actors/StaticMeshActor.h"
#include "Engine/World.h"
#include "Rendering/SceneInterface.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryArchive.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include "StaticMeshTestAccess.h"
#include "Texture/TextureDerivedData.h"
#include "Texture/Texture2D.h"
#include "TextureDDSFixtures.h"
#include "AssetForge/Builtins/TextureCubeFactory.h"
#include "AssetForge/Builtins/VolumeTextureFactory.h"
#include "RHITransition.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/Shader.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "Texture/Texture2DRenderResource.h"
#include "TexturePlatformDataTestFixtures.h"

#include <gtest/gtest.h>
#include <vulkan/vulkan.hpp>
#include <latch>
#include "VulkanRHIPrivate.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"
#include "Texture/TextureCubeRenderResource.h"
#include "Texture/VolumeTextureRenderResource.h"

#include "NativeDObjectTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	struct FTextureCookTestAccess
	{
		static auto GetCookedLoad(const DTexture& Texture) { return Texture.CookedLoad; }
		static auto CopyCookedLoad(const DTexture& Texture) -> FPackageResourceRequest
		{
			check(Texture.CookedLoad);
			return *Texture.CookedLoad;
		}
	};
}

namespace
{
	auto WriteNpotTextureFixture(const std::filesystem::path& Path) -> void
	{
		// Keep the compressed mip chain above the external-bulk threshold so
		// cooked loading can validate missing and corrupt sidecars as well as NPOT edges.
		constexpr uint16 Width = 1025;
		constexpr uint16 Height = 513;
		if (Path.extension() == ".dds")
		{
			Durin::FByteBuffer Pixels(Width * Height * 4);
			for (uint32 Index = 0; Index < Width * Height; ++Index)
			{
				if (Index % Width == Width - 1) std::fill_n(Pixels.begin() + Index * 4, 3, std::byte{255});
				Pixels[Index * 4 + 3] = std::byte{255};
			}
			ASSERT_TRUE(Durin::Testing::WriteTextureDDS(Path, 29, Width, Height, 1, Pixels));
			return;
		}
		std::array<uint8, 18> Header{};
		Header[2] = 2;
		Header[12] = static_cast<uint8>(Width);
		Header[13] = static_cast<uint8>(Width >> 8);
		Header[14] = static_cast<uint8>(Height);
		Header[15] = static_cast<uint8>(Height >> 8);
		Header[16] = 32;
		Header[17] = 0x28;
		std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
		Stream.write(reinterpret_cast<const char*>(Header.data()), Header.size());
		for (uint16 Y = 0; Y < Height; ++Y)
		{
			for (uint16 X = 0; X < Width; ++X)
			{
				const uint8 Value = X == Width - 1 ? 255 : 0;
				const std::array<uint8, 4> Pixel = {Value, Value, Value, 255};
				Stream.write(reinterpret_cast<const char*>(Pixel.data()), Pixel.size());
			}
		}
	}

	auto WriteU32(Durin::FByteBuffer& Bytes, size_t Offset, uint32 Value) -> void
	{
		ASSERT_LE(Offset + 4, Bytes.size());
		for (uint32 Byte = 0; Byte < 4; ++Byte)
			Bytes[Offset + Byte] = static_cast<std::byte>(Value >> (Byte * 8));
	}

	auto WriteU64(Durin::FByteBuffer& Bytes, size_t Offset, uint64 Value) -> void
	{
		ASSERT_LE(Offset + 8, Bytes.size());
		for (uint32 Byte = 0; Byte < 8; ++Byte)
			Bytes[Offset + Byte] = static_cast<std::byte>(Value >> (Byte * 8));
	}

	auto ReadU64(const Durin::FByteBuffer& Bytes, size_t Offset) -> uint64
	{
		uint64 Value = 0;
		for (uint32 Byte = 0; Byte < 8; ++Byte)
			Value |= std::to_integer<uint64>(Bytes[Offset + Byte]) << (Byte * 8);
		return Value;
	}

	auto RefreshEnvelopeHeaderHash(Durin::FByteBuffer& Bytes) -> void
	{
		const uint64 HeaderBytes = ReadU64(Bytes, 32);
		std::ranges::fill(std::span(Bytes).subspan(48, 16), std::byte{});
		const Durin::FXxHash128 Hash = Durin::FXxHash128::HashBuffer(
			std::span(Bytes).first(static_cast<size_t>(HeaderBytes)));
		WriteU64(Bytes, 48, Hash.HashLow);
		WriteU64(Bytes, 56, Hash.HashHigh);
	}

	auto ContainsText(Durin::FByteView Bytes, std::string_view Text) -> bool
	{
		const Durin::FByteView TextBytes =
			std::as_bytes(std::span{Text.data(), Text.size()});
		return std::search(Bytes.begin(), Bytes.end(),
			TextBytes.begin(), TextBytes.end()) != Bytes.end();
	}

	class FTextureCookTests : public Durin::Testing::TTaskTest<2, true>
	{
	protected:
		static auto SetUpTestSuite() -> void
		{
			ASSERT_NO_FATAL_FAILURE(TTaskTest::SetUpTestSuite());
			Durin::Testing::LoadAssetBuildModulesForTests();
			Durin::InitializeAssetCompilingManager();
		}

		static auto TearDownTestSuite() -> void
		{
			// Retire compilers before the resource-update suite closes task admission.
			Durin::ShutdownAssetCompilingManager();
			TTaskTest::TearDownTestSuite();
		}
	};

}

TEST_F(FTextureCookTests, ColdCookRebuildsFromAuthoredPixelsWithoutSourceOrDdc)
{
	std::optional<Durin::UnifiedError::FError> LoadError;
	std::string Error;
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "TextureColdAuthoredCook";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	const std::filesystem::path ContentRoot = Root / "Content";
	const std::filesystem::path CacheRoot = Root / "DerivedDataCache";
	const std::filesystem::path CookRoot = std::filesystem::absolute(Root / "Cook");
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::RegisterMountPointForTests(
		"/TextureColdCookTests/", ContentRoot.generic_string() + "/");
	FScopedDerivedDataCacheRoot ScopedCache(CacheRoot);
	const std::filesystem::path Source = Root / "ColdCook.tga";
	WriteNpotTextureFixture(Source);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureColdCookTests/Texture", AssetPath));
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported =
		Durin::AssetForge::Builtins::ImportTexture2DForTest(
			Source.generic_string(), AssetPath.GetView());
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_TRUE(Imported.Asset->GetSource().IsValid());
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(std::filesystem::remove(Source));
	Durin::Testing::RemoveTestWorkDirectory(CacheRoot / "records" / "v6" / "Texture2D");

	Durin::DTexture2D* Loaded = nullptr;
	const auto Load =
		Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), &LoadError);
		Loaded = Load;
	ASSERT_TRUE(Load) << (LoadError ? LoadError->ToString() : "");
	ASSERT_NE(Loaded, nullptr);
	ASSERT_TRUE(Loaded->FinishCachePlatformData());
	Loaded->SetPlatformData(nullptr);
	ASSERT_FALSE(Loaded->HasPlatformData());
	Durin::FCookContext Cook(
		Durin::GetHostCookPlatform(),
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Loaded->GetPackage())) << Error;
	EXPECT_FALSE(Loaded->HasPlatformData());
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Cook, CookRoot)) << Error;
	EXPECT_TRUE(std::filesystem::is_regular_file(
		CookRoot / "Content/TextureColdCookTests/Texture.dasset"));
	EXPECT_TRUE(std::filesystem::is_regular_file(
		CookRoot / "Content/TextureColdCookTests/Texture.dbulk"));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}


namespace
{
	using namespace Durin;

	// Each base quadrant is one BC block, so a row/column flip changes the slot independently of compression.
	auto CubeMarker(uint32 Face, uint32 Level, uint32 X, uint32 Y) -> std::array<uint8, 4>
	{
		return {uint8(24 + Face * 40), uint8(Level ? 40 + Level * 50 : 30 + Y * 190),
			uint8(Level ? 210 - Level * 55 : 20 + X * 210), 255};
	}

	auto CheckSlicedSamples(FRHICommandListImmediate& Commands, FTextureRHIRef Cube, FTextureRHIRef Volume,
		const FShaderCode& Code) -> void
	{
		auto Shader = GDynamicRHI->RHICreateShader(Code);
		ASSERT_TRUE(Shader);
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Pipeline = GDynamicRHI->RHICreateComputePipelineState("SampleCookedDDS", Initializer);
		ASSERT_TRUE(Pipeline);
		auto Output = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
			"SlicedDDSReadback", 50, 1, EPixelFormat::RGBA8_UNORM).SetFlags(
				ETextureCreateFlags::Storage | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
		ASSERT_TRUE(Output);
		auto CubeView = Commands.CreateShaderResourceView(Cube, FRHIViewDesc::CreateTextureSRV());
		auto VolumeView = Commands.CreateShaderResourceView(Volume, FRHIViewDesc::CreateTextureSRV());
		auto Sampler = GDynamicRHI->RHICreateSampler(FRHISamplerDesc::PointRepeat());
		auto Target = Commands.CreateUnorderedAccessView(Output, FRHIViewDesc::CreateTextureUAV());
		ASSERT_TRUE(CubeView && VolumeView && Sampler && Target);
		Commands.Transition({Cube, ERHIAccess::GraphicsShaderRead, ERHIAccess::ComputeShaderRead});
		Commands.Transition({Volume, ERHIAccess::GraphicsShaderRead, ERHIAccess::ComputeShaderRead});
		Commands.Transition({Output, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite});
		Commands.SetComputePipelineState(*Pipeline);
		const std::array Parameters{
			FRHIShaderParameterResource{.Resource = CubeView.GetReference(), .SetIndex = 0, .BindingIndex = 0, .Type = ERHIBindingType::Texture},
			FRHIShaderParameterResource{.Resource = VolumeView.GetReference(), .SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::Texture},
			FRHIShaderParameterResource{.Resource = Sampler.GetReference(), .SetIndex = 0, .BindingIndex = 2, .Type = ERHIBindingType::Sampler},
			FRHIShaderParameterResource{.Resource = Target.GetReference(), .SetIndex = 0, .BindingIndex = 3, .Type = ERHIBindingType::StorageImage}};
		Commands.SetShaderParameters(Shader, Parameters);
		Commands.Dispatch(50, 1, 1);
		Commands.Transition({Output, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::GraphicsShaderRead});
		Commands.Transition({Cube, ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead});
		Commands.Transition({Volume, ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead});
		FByteBuffer Bytes;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Bytes));
		ASSERT_EQ(Bytes.size(), 200u);
		for (uint32 Index = 0; Index < 42; ++Index)
		{
			SCOPED_TRACE(Index);
			auto Expected = CubeMarker(Index / 7, Index % 7 < 4 ? 0 : Index % 7 - 3, Index % 7 % 2, Index % 7 / 2);
			for (uint32 Channel = 0; Channel < 4; ++Channel)
				EXPECT_NEAR(std::to_integer<int>(Bytes[Index * 4 + Channel]), Expected[Channel], 6);
		}
		for (uint32 Index = 0; Index < 8; ++Index)
			EXPECT_EQ(std::to_integer<int>(Bytes[(42 + Index) * 4]), 19 + 30 * Index);
	}
}

TEST_F(FTextureCookTests, DDSFacesAndDepthSurviveReimportColdReloadCookAndSampling)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Root = Testing::GetTestWorkDirectory() / "SlicedDDS";
	Testing::RemoveTestWorkDirectory(Root);
	std::filesystem::create_directories(Root / "Content");
	Testing::RegisterMountPointForTests("/DDSCook/", (Root / "Content").generic_string() + "/");
	const auto CookRoot = std::filesystem::absolute(Root / "Cook");
	const auto Cache = Root / "Cache";
	FScopedDerivedDataCacheRoot ScopedCache(Cache);
	FPackagePath BlockPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/DDSCook/Blocks", BlockPath));
	const auto BlockFile = Root / "Blocks.dds";
	FByteBuffer Blocks(24);
	Blocks[2] = std::byte{17};
	ASSERT_TRUE(Testing::WriteTextureDDS(BlockFile, 71, 4, 4, 3, Blocks));
	TStrongObjectPtr<DTexture2DFactory> BlockFactory(NewObject<DTexture2DFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	BlockFactory->SetPreserveDDSBlocks(true);
	auto* BlockTexture = Cast<DTexture2D>(Testing::ImportFactoryAssetForTest(BlockPath, DTexture2D::StaticClass(),
		BlockFile.generic_string(), BlockFactory.Get()));
	ASSERT_TRUE(BlockTexture && BlockTexture->FinishCachePlatformData());
	const auto Identity = BlockTexture->GetSource().GetIdentity();
	Blocks[2] = std::byte{32};
	Blocks[18] = std::byte{9};
	ASSERT_TRUE(Testing::WriteTextureDDS(BlockFile, 71, 4, 4, 3, Blocks));
	ASSERT_TRUE(ReimportTexture2D(*BlockTexture));
	EXPECT_EQ(Identity, BlockTexture->GetSource().GetIdentity());
	ASSERT_TRUE(SavePackageDetailed(BlockTexture->GetPackage()));
	ASSERT_TRUE(UnloadPackage(BlockPath));
	ASSERT_TRUE(std::filesystem::remove(BlockFile));
	Testing::RemoveTestWorkDirectory(Cache / "records" / "v6" / "Texture2D");
	BlockTexture = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(BlockPath));
	ASSERT_TRUE(BlockTexture && BlockTexture->FinishCachePlatformData());
	auto CheckBlocks = [&](DTexture2D& Texture) {
		const auto* Data = Texture.GetPlatformData();
		ASSERT_TRUE(Data);
		ASSERT_EQ(Data->Mips.size(), 3u);
		for (uint32 I = 0; I < 3; ++I)
			EXPECT_TRUE(std::ranges::equal(Data->Mips[I].Pixels.GetBytes(), FByteView(Blocks).subspan(I * 8, 8)));
	};
	EXPECT_EQ(BlockTexture->GetSource().GetRetainedDDSSize(), 172u);
	CheckBlocks(*BlockTexture);
	FPackagePath CubePath, VolumePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/DDSCook/Cube", CubePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/DDSCook/Volume", VolumePath));
	const auto CubeFile = Root / "Cube.DDS", VolumeFile = Root / "Volume.dds";
	std::vector<std::array<uint8, 4>> Pixels;
	for (uint32 Face = 0; Face < 6; ++Face)
		for (uint32 Level = 0; Level < 4; ++Level)
			for (uint32 Y = 0; Y < (8u >> Level); ++Y)
				for (uint32 X = 0; X < (8u >> Level); ++X)
					Pixels.push_back(CubeMarker(Face, Level, X / 4, Y / 4));
	std::vector<uint8> Voxels;
	for (uint32 Index = 0; Index < 8; ++Index)
		Voxels.insert(Voxels.end(), Index < 5 ? 16 : Index < 7 ? 4 : 1, uint8(19 + Index * 30));
	auto Write = [&] {
		ASSERT_TRUE(Testing::WriteTextureDDS(CubeFile, 28, 8, 8, 4, std::as_bytes(std::span(Pixels)), 1, 0, true));
		ASSERT_TRUE(Testing::WriteTextureDDS(VolumeFile, 61, 4, 4, 3, std::as_bytes(std::span(Voxels)), 1, 5));
	};
	Pixels.back()[0] = 0;
	Voxels.back() = 0;
	ASSERT_NO_FATAL_FAILURE(Write());
	TStrongObjectPtr<DTextureCubeFactory> CubeFactory(NewObject<DTextureCubeFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	TStrongObjectPtr<DVolumeTextureFactory> VolumeFactory(NewObject<DVolumeTextureFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto* Cube = Cast<DTextureCube>(Testing::ImportFactoryAssetForTest(CubePath, DTextureCube::StaticClass(),
		CubeFile.generic_string(), CubeFactory.Get()));
	auto* Volume = Cast<DVolumeTexture>(Testing::ImportFactoryAssetForTest(VolumePath, DVolumeTexture::StaticClass(),
		VolumeFile.generic_string(), VolumeFactory.Get()));
	ASSERT_TRUE(Cube && Volume);
	EXPECT_EQ(DFactory::FindFactoryForFile(CubeFile.generic_string()).value()->GetSupportedClass(), DTextureCube::StaticClass());
	EXPECT_EQ(DFactory::FindFactoryForFile(VolumeFile.generic_string()).value()->GetSupportedClass(), DVolumeTexture::StaticClass());
	const auto FirstCube = Cube->GetSource().GetIdentity(), FirstVolume = Volume->GetSource().GetIdentity();
	Pixels.back() = CubeMarker(5, 3, 0, 0);
	Voxels.back() = 229;
	ASSERT_NO_FATAL_FAILURE(Write());
	FReimportResult Rebuilt;
	CubeFactory->Reimport(*Cube, [&](FReimportResult Result) { Rebuilt = std::move(Result); });
	ASSERT_TRUE(Rebuilt) << Rebuilt.Message;
	Rebuilt = {};
	const std::array Files{VolumeFile.generic_string()};
	VolumeFactory->ReimportFromFiles(*Volume, Files, [&](FReimportResult Result) { Rebuilt = std::move(Result); });
	ASSERT_TRUE(Rebuilt) << Rebuilt.Message;
	const auto CubeId = Cube->GetSource().GetIdentity(), VolumeId = Volume->GetSource().GetIdentity();
	EXPECT_NE(CubeId, FirstCube);
	EXPECT_NE(VolumeId, FirstVolume);
	ASSERT_TRUE(SavePackageDetailed(Cube->GetPackage()));
	ASSERT_TRUE(SavePackageDetailed(Volume->GetPackage()));
	ASSERT_TRUE(UnloadPackage(CubePath));
	ASSERT_TRUE(UnloadPackage(VolumePath));
	ASSERT_TRUE(std::filesystem::remove(CubeFile));
	ASSERT_TRUE(std::filesystem::remove(VolumeFile));
	Testing::RemoveTestWorkDirectory(Cache / "records");
	Cube = LoadObject<DTextureCube>(Testing::MakePackageLeafAssetObjectPathForTests(CubePath));
	Volume = LoadObject<DVolumeTexture>(Testing::MakePackageLeafAssetObjectPathForTests(VolumePath));
	ASSERT_TRUE(Cube && Volume);
	ASSERT_TRUE(Cube->FinishCachePlatformData() && Volume->FinishCachePlatformData());
	EXPECT_EQ(CubeId, Cube->GetSource().GetIdentity());
	EXPECT_EQ(VolumeId, Volume->GetSource().GetIdentity());
	ASSERT_EQ(Cube->GetSource().GetLayers().front().NumMips, 4u);
	ASSERT_EQ(Volume->GetSource().GetLayers().front().NumMips, 3u);
	EXPECT_TRUE(CubeFactory->GetReimportCapabilities(*Cube).bCanReimport);
	EXPECT_TRUE(VolumeFactory->GetReimportCapabilities(*Volume).bCanReimport);
	{
		FCookContext Cook(GetHostCookPlatform(), ECookTargetProfile::Game);
		ASSERT_TRUE(Cook.AddPackage(BlockTexture->GetPackage()));
		ASSERT_TRUE(Cook.AddPackage(Cube->GetPackage()));
		ASSERT_TRUE(Cook.AddPackage(Volume->GetPackage()));
		ASSERT_TRUE(Testing::PublishCookFixture(Cook, CookRoot));
	}
	ASSERT_TRUE(UnloadPackage(CubePath));
	ASSERT_TRUE(UnloadPackage(VolumePath));
	ASSERT_TRUE(UnloadPackage(BlockPath));
	Testing::RemoveTestWorkDirectory(Cache);
	FModuleManager::Get().LoadModule("RenderCore");
	std::optional<Testing::FScopedRenderingEnvironment> Rendering(std::in_place);
	FShaderCompileOptions Options(VulkanShaderTarget);
	Options.EntryPoints = {"ComputeMain"};
	Options.Frequencies = {EShaderFrequency::Compute};
	Options.VirtualShaderPath = "/Engine/Qualification/SlicedDDS";
	const auto Compiled = FShaderCompilingManager::Get().CompileMountedSync(Options);
	ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(CookRoot, "DDSCook"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EnqueueRenderCommand("BeginDDSUpload", [](FRHICommandListImmediate& Commands) {
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.GetExecutor().SubmitBeginFrame();
	});
	Cube = LoadObject<DTextureCube>(Testing::MakePackageLeafAssetObjectPathForTests(CubePath));
	Volume = LoadObject<DVolumeTexture>(Testing::MakePackageLeafAssetObjectPathForTests(VolumePath));
	ASSERT_TRUE(Cube && Volume);
	ASSERT_TRUE(Cube->FinishCachePlatformData() && Volume->FinishCachePlatformData());
	FlushRenderingCommands();
	ASSERT_TRUE(Cube->GetResource() && Volume->GetResource());
	BlockTexture = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(BlockPath));
	ASSERT_TRUE(BlockTexture && BlockTexture->FinishCachePlatformData());
	EXPECT_EQ(BlockTexture->GetSource().GetRetainedDDSSize(), 0u);
	CheckBlocks(*BlockTexture);
	EXPECT_FALSE(Cube->GetSource().IsValid() || Volume->GetSource().IsValid());
	EnqueueRenderCommand("SampleDDS", [C = Cube->GetResource()->GetTextureRHI_GameThread(),
		V = Volume->GetResource()->GetTextureRHI_GameThread(), &Compiled](FRHICommandListImmediate& Commands) {
		CheckSlicedSamples(Commands, C, V, Compiled.CompiledShaders.front().GetShaderCode());
		Commands.GetExecutor().SubmitEndFrame();
	});
	FlushRenderingCommands();
	ASSERT_TRUE(Testing::EnsurePackageNotResident(BlockPath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(CubePath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(VolumePath));
	FlushRenderingCommands();
	Rendering.reset();
	ASSERT_TRUE(Runtime.Restore());
}

TEST_F(FTextureCookTests, CookedPackageIsDeterministicAndLoadsWithoutSourceOrDdc)
{
	std::optional<Durin::UnifiedError::FError> LoadResultError;
	std::string Error;
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "TextureCookedConsumer";
	const std::filesystem::path CacheRoot = Root / "DerivedDataCache";
	const std::filesystem::path ContentRoot = Root / "Content";
	const std::filesystem::path CookRoot = std::filesystem::absolute(Root / "Cook");
	const std::filesystem::path SecondCookRoot = std::filesystem::absolute(Root / "CookSecond");
	const std::filesystem::path DiagnosticCookRoot =
		std::filesystem::absolute(Root / "CookDiagnostic");
	Durin::Testing::RemoveTestWorkDirectory(Root);
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::RegisterMountPointForTests(
		"/TextureCookTests/", ContentRoot.generic_string() + "/");
	FScopedDerivedDataCacheRoot ScopedCache(CacheRoot);

	const std::filesystem::path Source = Root / "NpotTexture.dds";
	WriteNpotTextureFixture(Source);
	auto Import = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureCookTests/Texture");
	ASSERT_TRUE(Import) << Import.Message;
	ASSERT_NE(Import.Asset, nullptr);
	ASSERT_NE(Import.Asset->GetPlatformData(), nullptr);
	const auto Original = *Import.Asset->GetPlatformData();
	ASSERT_EQ(Original.PixelFormat, Durin::EPixelFormat::BC1_UNORM_SRGB);
	Durin::FPackagePath AuthoredPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCookTests/Texture", AuthoredPath));
	ASSERT_TRUE(Durin::UnloadPackage(AuthoredPath));
	ASSERT_TRUE(std::filesystem::remove(Source));
	Durin::Testing::RemoveTestWorkDirectory(CacheRoot / "records" / "v6" / "Texture2D");
	Import.Asset = Durin::LoadObject<Durin::DTexture2D>(
		Durin::Testing::MakePackageLeafAssetObjectPathForTests(AuthoredPath), &LoadResultError);
	ASSERT_NE(Import.Asset, nullptr);
	ASSERT_TRUE(Import.Asset->FinishCachePlatformData());
	ExpectPlatformDataEqual(*Import.Asset->GetPlatformData(), Original);
	Import.Asset->GetSource().ReleaseSourceMemory();
	Import.Asset->SetPlatformData(nullptr);
	Import.Asset->BeginCachePlatformData();
	ASSERT_TRUE(Import.Asset->FinishCachePlatformData());
	ExpectPlatformDataEqual(*Import.Asset->GetPlatformData(), Original);
	Import.Asset->Filter = Durin::ETextureFilter::Nearest;
	Import.Asset->AddressX = Durin::ETextureAddress::Mirror;
	Import.Asset->AddressY = Durin::ETextureAddress::Clamp;
	const Durin::FTexturePlatformData ExpectedPlatformData = *Import.Asset->GetPlatformData();
	const Durin::FXxHash128 SourceIdentityBeforeCook =
		Import.Asset->GetSource().GetIdentity();
	ASSERT_NE(Import.Asset->GetAssetImportData(), nullptr);
	const Durin::FSourceFile* ImportedSource =
		Import.Asset->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	const Durin::FSourceFile SourceBeforeCook =
		*ImportedSource;
	const bool bPackageDirtyBeforeCook = Import.Asset->GetPackage()->IsDirty();

	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::FModuleManager::Get().LoadModuleChecked("Engine");
	std::optional<Durin::Testing::FScopedRenderingEnvironment> Rendering(std::in_place);
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	// Compile the sampling fixture while authored shaders are available.
	Durin::TStrongObjectPtr<Durin::DMaterial> SampleMaterial(Durin::NewObject<Durin::DMaterial>());
	auto* Sample = Durin::NewObject<Durin::DMaterialExpressionTextureSampleParameter2D>(SampleMaterial.Get(), Durin::NAME_None);
	Sample->Id = Durin::FGuid::NewGuid();
	Sample->Metadata.Id = Durin::FGuid::NewGuid();
	const Durin::FName TextureName("SampleTexture");
	Sample->Metadata.Name = TextureName;
	Durin::FMaterialRootInputs Outputs;
	Outputs.Get(Durin::EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(SampleMaterial->SetMaterialExpressions(std::array<Durin::DMaterialExpression*, 1>{Sample}, Outputs));
	const auto FeatureLevel = Durin::FSceneInterface::GetDefaultFeatureLevel();
	SampleMaterial->CacheResourceShadersForRendering(FeatureLevel);
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*SampleMaterial);
	{
		const auto SampleProgram = SampleMaterial->GetGameThreadShaderMap(FeatureLevel);
		ASSERT_TRUE(SampleProgram);
		ASSERT_EQ(SampleProgram->GetCompilationOutput().FeatureLevel, FeatureLevel);
	}

	Durin::FCookContext First(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(First.AddPackage(Import.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(First, CookRoot)) << Error;
	EXPECT_EQ(Import.Asset->GetSource().GetIdentity(), SourceIdentityBeforeCook);

	Durin::FCookContext Second(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(Second.AddPackage(Import.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Second, SecondCookRoot)) << Error;

	Durin::FCookContext Diagnostic(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game,
		true);
	ASSERT_TRUE(Diagnostic.AddPackage(Import.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Diagnostic, DiagnosticCookRoot)) << Error;
	ASSERT_NE(Import.Asset->GetAssetImportData(), nullptr);
	ImportedSource = Import.Asset->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	EXPECT_EQ(*ImportedSource, SourceBeforeCook);
	EXPECT_EQ(Import.Asset->GetPackage()->IsDirty(), bPackageDirtyBeforeCook);

	Durin::FByteBuffer FirstPackage;
	Durin::FByteBuffer SecondPackage;
	Durin::FByteBuffer FirstBulk;
	Durin::FByteBuffer SecondBulk;
	Durin::FByteBuffer DiagnosticPackage;
	auto FirstPackageRead = Durin::FFileHelper::LoadFileToArray((CookRoot / "Content/TextureCookTests/Texture.dasset"));
	ASSERT_TRUE(FirstPackageRead) << FirstPackageRead.error().GetMessage();
	FirstPackage = std::move(*FirstPackageRead);
	auto SecondPackageRead = Durin::FFileHelper::LoadFileToArray((SecondCookRoot / "Content/TextureCookTests/Texture.dasset"));
	ASSERT_TRUE(SecondPackageRead) << SecondPackageRead.error().GetMessage();
	SecondPackage = std::move(*SecondPackageRead);
	auto FirstBulkRead = Durin::FFileHelper::LoadFileToArray((CookRoot / "Content/TextureCookTests/Texture.dbulk"));
	ASSERT_TRUE(FirstBulkRead) << FirstBulkRead.error().GetMessage();
	FirstBulk = std::move(*FirstBulkRead);
	auto SecondBulkRead = Durin::FFileHelper::LoadFileToArray((SecondCookRoot / "Content/TextureCookTests/Texture.dbulk"));
	ASSERT_TRUE(SecondBulkRead) << SecondBulkRead.error().GetMessage();
	SecondBulk = std::move(*SecondBulkRead);
	auto DiagnosticPackageRead = Durin::FFileHelper::LoadFileToArray((DiagnosticCookRoot / "Content/TextureCookTests/Texture.dasset"));
	ASSERT_TRUE(DiagnosticPackageRead) << DiagnosticPackageRead.error().GetMessage();
	DiagnosticPackage = std::move(*DiagnosticPackageRead);
	EXPECT_EQ(FirstPackage, SecondPackage);
	EXPECT_EQ(FirstBulk, SecondBulk);
	EXPECT_FALSE(ContainsText(FirstPackage, "SourceFile"));
	EXPECT_FALSE(ContainsText(FirstPackage, "SourceImportData"));
	EXPECT_FALSE(ContainsText(FirstPackage, "SourceContentHash"));
	EXPECT_FALSE(ContainsText(FirstPackage, "SourceWidth"));
	EXPECT_TRUE(ContainsText(DiagnosticPackage, "AssetImportData"));
	EXPECT_TRUE(ContainsText(DiagnosticPackage, "Hint"));
	EXPECT_FALSE(ContainsText(DiagnosticPackage, "SourceImportData"));
	EXPECT_FALSE(ContainsText(DiagnosticPackage, "SourceContentHash"));

	Durin::FTexturePlatformData DecodedPlatformData;
	Durin::FMemoryReader PayloadAr(
		FirstBulk, Durin::EArchivePurpose::CookedPayload, {.Target = {"Win64", "Game"}});
	DecodedPlatformData.Serialize(PayloadAr);
	ASSERT_FALSE(PayloadAr.IsError()) << PayloadAr.GetError();
	ASSERT_TRUE(Durin::RequireArchiveEnd(PayloadAr));
	ExpectPlatformDataEqual(DecodedPlatformData, ExpectedPlatformData);
	ASSERT_EQ(DecodedPlatformData.Mips.back().Width, 1u);
	ASSERT_EQ(DecodedPlatformData.Mips.back().Height, 1u);

	const std::filesystem::path CorruptRoot =
		std::filesystem::absolute(Root / "CookCorrupt");
	std::filesystem::copy(CookRoot, CorruptRoot,
		std::filesystem::copy_options::recursive);
	Durin::FByteBuffer CorruptBulk = FirstBulk;
	CorruptBulk.back() ^= std::byte{0x80};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		std::as_bytes(std::span(CorruptBulk)),
		CorruptRoot / "Content/TextureCookTests/Texture.dbulk"));

	Durin::Testing::RemoveTestWorkDirectory(CacheRoot);
	Durin::Testing::RemoveTestWorkDirectory(Root / "Content" / "Textures");
	Durin::Testing::FScopedAssetRuntimeForTests AssetRuntime;
	ASSERT_TRUE(AssetRuntime.RestartCooked(CookRoot, "TextureCookTests"));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	Durin::FPackagePath CookedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureCookTests/Texture", CookedPath));
	const Durin::FPackageCatalogEntry CookedAssetData =
		Durin::FindPackageExact(CookedPath);
	ASSERT_NE(CookedAssetData, nullptr);
	ASSERT_EQ(CookedAssetData->TopLevelAssets.size(), 1u);
	const Durin::FTopLevelAssetPath CookedAssetPath =
		CookedAssetData->TopLevelAssets.front().AssetPath;
	Durin::EnqueueRenderCommand("BeginCookedTextureUploadFrame",
		[](Durin::FRHICommandListImmediate& CommandList) {
			CommandList.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			CommandList.GetExecutor().SubmitBeginFrame();
		});
	Durin::DTexture2D* CookedTexture = nullptr;
	const auto LoadResult =
		Durin::LoadObject<Durin::DTexture2D>(CookedAssetPath, &LoadResultError);
		CookedTexture = LoadResult;
	ASSERT_TRUE(LoadResult) << (LoadResultError ? LoadResultError->ToString() : "");
	ASSERT_NE(CookedTexture, nullptr);
	EXPECT_FALSE(CookedTexture->GetSource().IsValid());
	EXPECT_EQ(CookedTexture->GetAssetImportData(), nullptr);
	ASSERT_TRUE(CookedTexture->GetResource());
	EXPECT_EQ(CookedTexture->Filter, Durin::ETextureFilter::Nearest);
	EXPECT_EQ(CookedTexture->AddressX, Durin::ETextureAddress::Mirror);
	EXPECT_EQ(CookedTexture->AddressY, Durin::ETextureAddress::Clamp);
	const auto* Proxy = static_cast<const Durin::FTexture2DResource*>(CookedTexture->GetResource());
	ASSERT_TRUE(Proxy->IsProxy());
	const auto* Default = Proxy->GetProxiedResource();
	ASSERT_NE(Default, nullptr);
	EXPECT_FALSE(Default->IsProxy());
	EXPECT_EQ(Proxy->GetSizeX(), 2u);
	EXPECT_EQ(Proxy->GetSizeY(), 2u);
	auto TextureReference = CookedTexture->GetTextureReferenceRHI();
	ASSERT_TRUE(TextureReference);
	const auto BulkStateBeforeGet = CookedTexture->GetCookedPlatformData().GetState();
	const auto PlatformBeforeGetIdentity = CookedTexture->GetPlatformDataShared();
	const Durin::DTexture2D& ConstTexture = *CookedTexture;
	EXPECT_EQ(ConstTexture.GetPlatformData(), nullptr);
	EXPECT_FALSE(CookedTexture->HasPlatformData());
	EXPECT_EQ(CookedTexture->GetCookedPlatformData().GetState(), BulkStateBeforeGet);
	EXPECT_EQ(CookedTexture->GetPlatformDataShared(), PlatformBeforeGetIdentity);
	// Complete decode without pumping publication, then invalidate its owner. A
	// finished old request must not install CPU data or resurrect a GPU update.
	Durin::TStrongObjectPtr<Durin::DTexture2D> Invalidated(
		Durin::NewObject<Durin::DTexture2D>());
	const_cast<Durin::FBulkData&>(Invalidated->GetCookedPlatformData()) = CookedTexture->GetCookedPlatformData();
	Invalidated->PostLoad();
	ASSERT_TRUE(Invalidated->GetResource());
	EXPECT_EQ(static_cast<const Durin::FTexture2DResource*>(Invalidated->GetResource())->GetProxiedResource(), Default);
	EXPECT_NE(Invalidated->GetResource(), CookedTexture->GetResource());
	Durin::EnqueueRenderCommand("CheckSharedTextureProxy",
		[Proxy, Default, TextureReference, Other = Invalidated->GetTextureReferenceRHI()](Durin::FRHICommandListImmediate&) {
			EXPECT_EQ(Proxy->GetSamplerStateRHI(), Default->GetSamplerStateRHI());
			EXPECT_EQ(Proxy->GetSamplerStateRHI(), Durin::FTextureResource::GetOrCreateSamplerState(Durin::FRHISamplerDesc::LinearRepeat()));
			ASSERT_NE(TextureReference, Other);
			EXPECT_FALSE(TextureReference->IsDefaultTexture());
			EXPECT_EQ(TextureReference->GetReferencedTexture_RenderThread(), Other->GetReferencedTexture_RenderThread());
		});
	const auto PendingIdentity = Durin::FTextureCookTestAccess::GetCookedLoad(*Invalidated);
	ASSERT_TRUE(PendingIdentity);
	EXPECT_FALSE(Invalidated->FinishCachePlatformData(-1.0));
	EXPECT_FALSE(Invalidated->FinishCachePlatformData(std::numeric_limits<double>::quiet_NaN()));
	EXPECT_FALSE(Invalidated->FinishCachePlatformData(std::numeric_limits<double>::infinity()));
	EXPECT_EQ(Durin::FTextureCookTestAccess::GetCookedLoad(*Invalidated), PendingIdentity);
	Invalidated->ReleaseResource();
	Durin::EnqueueRenderCommand("CheckIndependentProxyRelease",
		[TextureReference, Other = Invalidated->GetTextureReferenceRHI()](Durin::FRHICommandListImmediate&) {
			EXPECT_TRUE(Other->IsDefaultTexture());
			EXPECT_FALSE(TextureReference->IsDefaultTexture());
		});
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Durin::FTextureCookTestAccess::GetCookedLoad(*Invalidated), PendingIdentity);
	EXPECT_FALSE(Invalidated->IsAsyncCacheComplete());
	EXPECT_FALSE(Invalidated->HasPlatformData());
	EXPECT_FALSE(Invalidated->HasPendingRenderResourceInitialization());
	const auto OldRequest = Durin::FTextureCookTestAccess::CopyCookedLoad(*Invalidated);
	const auto DecodeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!OldRequest.IsReady() && std::chrono::steady_clock::now() < DecodeDeadline) std::this_thread::yield();
	ASSERT_TRUE(OldRequest.IsReady());
	EXPECT_FALSE(Invalidated->FinishCachePlatformData(0.0)); // Query must not publish even a ready result.
	ASSERT_FALSE(Invalidated->HasPlatformData());
	Invalidated->SetPlatformData(nullptr); // CPU-product mutation retires the old preparation.
	const auto CacheDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!CookedTexture->IsAsyncCacheComplete() && std::chrono::steady_clock::now() < CacheDeadline)
	{
		Durin::ProcessThreadUntilIdle();
		std::this_thread::yield();
	}
	ASSERT_TRUE(CookedTexture->GetResource());
	EXPECT_FALSE(CookedTexture->GetResource()->IsProxy());
	EXPECT_EQ(CookedTexture->GetTextureReferenceRHI(), TextureReference);
	Durin::EnqueueRenderCommand("CheckInstalledSampler", [Default, Real = CookedTexture->GetResource()](Durin::FRHICommandListImmediate&) {
		auto Desc = Durin::FRHISamplerDesc::PointRepeat();
		Desc.AddressU = Durin::ESamplerAddressMode::MirroredRepeat;
		Desc.AddressV = Durin::ESamplerAddressMode::ClampToEdge;
		EXPECT_NE(Real->GetSamplerStateRHI(), Default->GetSamplerStateRHI());
		EXPECT_EQ(Real->GetSamplerStateRHI(), Durin::FTextureResource::GetOrCreateSamplerState(Desc));
		Desc.MaxLod = 0;
		EXPECT_NE(Real->GetSamplerStateRHI(), Durin::FTextureResource::GetOrCreateSamplerState(Desc));
	});
	ASSERT_TRUE(CookedTexture->HasPlatformData()); // PostLoad finishes without MapChange or a blocking getter.
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*CookedTexture).FinishCachePlatformData());
	ASSERT_NE(CookedTexture->GetPlatformData(), nullptr);
	const auto* InstalledPlatform = CookedTexture->GetPlatformData();
	const auto InstalledPlatformDataIdentity = CookedTexture->GetPlatformDataShared();
	ASSERT_TRUE(static_cast<Durin::DTexture&>(*CookedTexture).FinishCachePlatformData());
	EXPECT_EQ(CookedTexture->GetPlatformData(), InstalledPlatform);
	EXPECT_EQ(CookedTexture->GetPlatformDataShared(), InstalledPlatformDataIdentity);
	auto* MissingPlatform = Durin::NewObject<Durin::DTexture2D>();
	MissingPlatform->CachePlatformData();
	EXPECT_FALSE(MissingPlatform->FinishCachePlatformData());
	EXPECT_EQ(MissingPlatform->GetResource(), nullptr);
	EXPECT_EQ(MissingPlatform->GetPlatformData(), nullptr);
	ExpectPlatformDataEqual(*CookedTexture->GetPlatformData(), ExpectedPlatformData);
	EXPECT_EQ(CookedTexture->GetAssetImportData(), nullptr);
	EXPECT_NE(CookedTexture->GetCookedPlatformData().GetMetadata().LogicalSize, 0u);
	for (uint32 Frame = 0; Frame < 4; ++Frame) Durin::ProcessThreadUntilIdle();
	EXPECT_FALSE(Invalidated->HasPlatformData());
	EXPECT_FALSE(Invalidated->HasPendingRenderResourceInitialization());
	EXPECT_EQ(Invalidated->GetResource(), nullptr);
	Invalidated->BeginCachePlatformData();
	ASSERT_TRUE(Invalidated->GetResource());
	EXPECT_EQ(static_cast<const Durin::FTexture2DResource*>(Invalidated->GetResource())->GetProxiedResource(), Default);
	const auto RetriedRequest = Durin::FTextureCookTestAccess::GetCookedLoad(*Invalidated);
	ASSERT_TRUE(RetriedRequest);
	EXPECT_FALSE(Invalidated->FinishCachePlatformData(0.0));
	// Explicit completion installs only this request, without pumping queued work.
	Durin::Tasks::FTaskEvent QueuedWork("TestTextureWaitIsolation");
	bool UnrelatedCallbackRan = false;
	auto Unrelated = Durin::Tasks::Launch("TestTextureWaitIsolation", [&] { UnrelatedCallbackRan = true; }, QueuedWork, Durin::Tasks::ETaskPriority::Default, Durin::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	QueuedWork.Trigger();
	ASSERT_TRUE(Invalidated->FinishCachePlatformData(10.0));
	EXPECT_FALSE(UnrelatedCallbackRan);
	EXPECT_TRUE(RetriedRequest->IsReady());
	ASSERT_TRUE(Invalidated->HasPlatformData());
	const auto InstalledRetry = Invalidated->GetPlatformDataShared();
	EXPECT_TRUE(Invalidated->FinishCachePlatformData(0.0));
	EXPECT_EQ(Invalidated->GetPlatformDataShared(), InstalledRetry);
	Durin::ProcessThreadUntilIdle();
	EXPECT_TRUE(UnrelatedCallbackRan);
	EXPECT_EQ(Invalidated->GetPlatformDataShared(), InstalledRetry); // Late wakeup does not install twice.
	auto* Retired = Invalidated.Get(); Invalidated.Reset(); Durin::MarkAsGarbage(Retired); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	auto& Renderer = Rendering->GetRenderer();
	Durin::TStrongObjectPtr<Durin::DWorld> SampleWorld(Durin::NewObject<Durin::DWorld>());
	ASSERT_TRUE(SampleWorld->InitWorld({.Renderer = &Renderer}));
	auto& Scene = *SampleWorld->GetRenderScene();
	auto* SampleMesh = Durin::Testing::CreateDebugTriangle();
	auto& LOD = Durin::FStaticMeshTestAccess::GetMutableRenderData(SampleMesh)->LODResources.front();
	const float Width = static_cast<float>(ExpectedPlatformData.Mips.front().Width);
	std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels> UVs;
	const auto VertexCount = LOD.VertexBuffers.PositionVertexBuffer.GetNumVertices();
	UVs[0].assign(VertexCount, {(Width - 0.5f) / Width, 0.0f});
	LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), VertexCount, 1);
	LOD.VertexBuffers.Finalize(LOD.NumTexCoords, LOD.bHasColorVertexData);
	auto* SampleInstance = Durin::DMaterialInstanceDynamic::Create(SampleMaterial.Get());
	ASSERT_TRUE(SampleInstance);
	ASSERT_TRUE(SampleInstance->SetTextureParameterValue(TextureName, CookedTexture));
	auto* SampleActor = SampleWorld->SpawnActor<Durin::AStaticMeshActor>();
	ASSERT_TRUE(SampleActor);
	auto* SampleComponent = SampleActor->GetStaticMeshComponent();
	SampleComponent->SetStaticMesh(SampleMesh);
	ASSERT_TRUE(SampleComponent->SetMaterial(SampleInstance));
	SampleWorld->SendAllEndOfFrameUpdates();
	ASSERT_EQ(FeatureLevel, Scene.GetFeatureLevel());
	auto MaterialProxy = SampleInstance->GetRenderProxy();
	ASSERT_TRUE(MaterialProxy);
	Durin::EnqueueRenderCommand("EndCookedTextureUploadFrame",
		[](Durin::FRHICommandListImmediate& CommandList) {
			CommandList.GetExecutor().SubmitEndFrame();
		});
	Durin::FlushRenderingCommands();
	struct FTextureCookUploadResult
	{
		bool bSucceeded = true;
		std::string Error;
		Durin::FByteBuffer SamplePixels;
	};
	auto UploadResult = std::make_shared<FTextureCookUploadResult>();
	bool Pending = false;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	do
	{
	Durin::EnqueueRenderCommand("ValidateCookedTextureUpload",
		[&Renderer, &Scene, TextureReference, ExpectedPlatformData, UploadResult, MaterialProxy, &Pending](
			Durin::FRHICommandListImmediate& CommandList) {
			++Durin::GRenderFrameCounterRenderThread;
			CommandList.GetExecutor().SubmitBeginFrame();
			struct FEndFrameGuard
			{
				Durin::FRHICommandListImmediate& CommandList;
				~FEndFrameGuard()
				{
					CommandList.GetExecutor().SubmitEndFrame();
				}
			} EndFrameGuard{CommandList};
			Durin::FRHITexture* TextureRHI =
				TextureReference->GetReferencedTexture_RenderThread();
			if (!TextureRHI
				|| TextureRHI->GetDimension() != Durin::ETextureDimension::Texture2D
				|| TextureRHI->GetSizeX() != ExpectedPlatformData.Mips.front().Width
				|| TextureRHI->GetSizeY() != ExpectedPlatformData.Mips.front().Height
				|| TextureRHI->GetFormat() != ExpectedPlatformData.PixelFormat
				|| TextureRHI->GetNumMips() != ExpectedPlatformData.Mips.size())
			{
				UploadResult->bSucceeded = false;
				UploadResult->Error =
					"Cooked Texture2D Vulkan resource descriptor did not match TXPL.";
				return;
			}

			EXPECT_NE(MaterialProxy->GetMaterialNoFallback(Scene.GetFeatureLevel()), nullptr);
			Durin::FRHITextureCreateDesc ColorDesc =
				Durin::FRHITextureCreateDesc::Create2D(
					"CookedTextureSampleColor", 17, 17, Durin::EPixelFormat::SRGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
						| Durin::ETextureCreateFlags::ShaderResource
						| Durin::ETextureCreateFlags::CPUReadback);
			Durin::FTextureRHIRef Color =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, ColorDesc);
			Durin::FSceneViewInitOptions View;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Unlit;
			View.ViewLocation = {0.0, 0.0, -1.0};
			View.UnconstrainedViewRect.Width = 17;
			View.UnconstrainedViewRect.Height = 17;
			Renderer.BeginFrame_RenderThread(CommandList);
			const auto Result = Durin::Tests::WarmupView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Color);
			Pending = Result == Durin::ERenderViewResult::RendererResourcesPending;
			if (Pending) return;
			if (Result != Durin::ERenderViewResult::Success)
			{
				UploadResult->bSucceeded = false;
				UploadResult->Error =
					"Failed to render the cooked Texture2D sample target.";
				return;
			}
			if (!Durin::GDynamicRHI->RHIReadTexture2D(
				CommandList, Color, 0, 0, UploadResult->SamplePixels))
			{
				UploadResult->bSucceeded = false;
				UploadResult->Error = "Failed to read the cooked Texture2D sample target.";
			}
		});
	Durin::FlushRenderingCommands();
		if (!Pending) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < Deadline);
	if (Pending) { UploadResult->bSucceeded=false; UploadResult->Error="Cooked texture view preparation timed out."; }
	EXPECT_TRUE(UploadResult->bSucceeded) << UploadResult->Error;
	if (UploadResult->bSucceeded)
	{
		ASSERT_EQ(UploadResult->SamplePixels.size(), 17u * 17u * 4u);
		const size_t Center = (8u * 17u + 8u) * 4u;
		EXPECT_GT(std::to_integer<uint8>(UploadResult->SamplePixels[Center]), 180u);
		EXPECT_GT(std::to_integer<uint8>(UploadResult->SamplePixels[Center + 1]), 180u);
		EXPECT_GT(std::to_integer<uint8>(UploadResult->SamplePixels[Center + 2]), 180u);
	}

	// A CPU decode failure must not invalidate an already published allocation.
	{
	ASSERT_TRUE(CookedTexture->FinishCachePlatformData());
	ASSERT_FALSE(CookedTexture->HasPendingRenderResourceInitialization());
	const auto PublishedBeforeFailure = CookedTexture->GetResource()->GetTextureRHI_GameThread();
	ASSERT_TRUE(PublishedBeforeFailure);
	const std::array InvalidBytes{std::byte{0}};
	auto InvalidCookedData = Durin::FBulkData::TryCreateDetached(InvalidBytes);
	ASSERT_TRUE(InvalidCookedData);
	// A failed first load retains its proxy until GC. A failed reload keeps the real allocation.
	auto* Failed = Durin::NewObject<Durin::DTexture2D>();
	const_cast<Durin::FBulkData&>(Failed->GetCookedPlatformData()) = *InvalidCookedData;
	Failed->PostLoad();
	EXPECT_FALSE(Failed->FinishCachePlatformData(10.0));
	Durin::FlushRenderingCommands();
	ASSERT_TRUE(Failed->GetResource());
	EXPECT_TRUE(Failed->GetResource()->IsProxy());
	EXPECT_TRUE(Failed->GetResource()->GetTextureRHI_GameThread());
	Durin::MarkAsGarbage(Failed);
	const_cast<Durin::FBulkData&>(CookedTexture->GetCookedPlatformData()) = std::move(*InvalidCookedData);
	CookedTexture->PostLoad();
	EXPECT_FALSE(CookedTexture->FinishCachePlatformData(10.0));
	EXPECT_TRUE(CookedTexture->IsAsyncCacheComplete());

	EXPECT_FALSE(CookedTexture->HasPlatformData());
	EXPECT_EQ(CookedTexture->GetResource()->GetTextureRHI_GameThread(), PublishedBeforeFailure);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(CookedTexture->GetResource()->GetTextureRHI_GameThread(), PublishedBeforeFailure);
	}

	SampleWorld->CleanupWorld();
	SampleWorld.Reset();
	Durin::FlushRenderingCommands();
	Durin::MarkAsGarbage(SampleMesh);
	MaterialProxy = nullptr;
	Durin::MarkAsGarbage(SampleInstance);
	Durin::MarkAsGarbage(SampleMaterial.Get());
	SampleMaterial.Reset();
	Durin::FlushRenderingCommands();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(CookedPath));
	CookedTexture = nullptr;
	Durin::EnqueueRenderCommand("RetireCookedTextureResource",
		[Reference = std::move(TextureReference)](
			Durin::FRHICommandListImmediate&) {});
	Durin::FlushRenderingCommands();
	Rendering.reset();
	ASSERT_TRUE(AssetRuntime.Restore());
	ASSERT_TRUE(std::filesystem::remove(CookRoot / "Content/TextureCookTests/Texture.dbulk"));
	// Catalog admission uses the index. The missing companion fails at first payload access.
	ASSERT_TRUE(AssetRuntime.RestartCooked(CookRoot, "TextureCookTests"));
	EXPECT_FALSE(Durin::LoadObject<Durin::DTexture2D>(CookedAssetPath, Durin::EObjectLoadFlags::NoWarn));
	ASSERT_TRUE(AssetRuntime.Restore());

	ASSERT_TRUE(AssetRuntime.RestartCooked(CorruptRoot, "TextureCookTests"));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	// A valid range can attach before the external bytes are verified.
	CookedTexture = Durin::LoadObject<Durin::DTexture2D>(CookedAssetPath);
	ASSERT_NE(CookedTexture, nullptr);
	{
		auto Payload = CookedTexture->GetCookedPlatformData();
		const auto Read = Payload.ReloadAsync().GetResult();
		ASSERT_FALSE(Read);
		EXPECT_EQ(Read.error().Status, Durin::EPackageResourceReadStatus::SegmentDigestMismatch);
	}
	EXPECT_FALSE(CookedTexture->FinishCachePlatformData(10.0));
	EXPECT_FALSE(CookedTexture->HasPlatformData());
	ASSERT_TRUE(AssetRuntime.Restore());
}

namespace
{
	auto MakeUpdatePlatform2D(std::byte Value) -> Durin::FTexturePlatformData
	{
		Durin::FTexturePlatformData Data;
		Data.PixelFormat = Durin::EPixelFormat::RGBA8_UNORM;
		auto& Mip = Data.Mips.emplace_back();
		Mip.Width = Mip.Height = 1;
		Mip.RowPitch = 4;
		Mip.Pixels = Durin::FSharedByteBuffer::Take(Durin::FByteBuffer(4, Value));
		return Data;
	}

	template<class TTexture>
	auto InstallUpdateInput(TTexture& Texture, std::byte Value) -> void
	{
		if constexpr (std::is_same_v<TTexture, Durin::DTexture2D>)
			Texture.SetPlatformData(std::make_unique<Durin::FTexturePlatformData>(MakeUpdatePlatform2D(Value)));
		else if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
		{
			auto Data = std::make_unique<Durin::FTextureCubePlatformData>();
			Data->PixelFormat = Durin::EPixelFormat::RGBA8_UNORM;
			for (auto& Face : Data->Faces) Face = MakeUpdatePlatform2D(Value);
			Texture.SetPlatformData(std::move(Data));
		}
		else
		{
			auto Data = std::make_unique<Durin::FVolumeTexturePlatformData>();
			Data->PixelFormat = Durin::EPixelFormat::RGBA8_UNORM;
			auto& Mip = Data->Mips.emplace_back();
			Mip.Width = Mip.Height = Mip.Depth = 1;
			Mip.RowPitch = Mip.DepthPitch = 4;
			Mip.Voxels = Durin::FSharedByteBuffer::Take(Durin::FByteBuffer(4, Value));
			Texture.SetPlatformData(std::move(Data));
		}
	}


	template<class TTexture>
	auto CheckTextureFamilyUpdateLifecycle() -> void
	{
		auto* Texture = Durin::NewObject<TTexture>();
		Durin::AddToRoot(Texture);
		InstallUpdateInput(*Texture, std::byte{0x11});
		ASSERT_TRUE(Texture->HasPlatformData());
		// All families release their private upload copy while retaining the initialized resource.
		using FPlatformData = std::remove_cvref_t<decltype(*Texture->GetPlatformData())>;
		auto UploadInput = std::make_shared<const FPlatformData>(*Texture->GetPlatformData());
		std::weak_ptr<const FPlatformData> RetainedInput = UploadInput;
		Durin::FTextureReference UploadReference;
		std::unique_ptr<Durin::FTextureResource> UploadedResource;
		if constexpr (std::is_same_v<TTexture, Durin::DTexture2D>)
			UploadedResource = std::make_unique<Durin::FTexture2DResource>(&UploadReference, UploadInput, *Texture);
		else if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
			UploadedResource = std::make_unique<Durin::FTextureCubeResource>(&UploadReference, UploadInput, *Texture);
		else
			UploadedResource = std::make_unique<Durin::FVolumeTextureResource>(&UploadReference, UploadInput);
		UploadInput.reset();
		EXPECT_FALSE(RetainedInput.expired());
		UploadedResource->BeginInit_GameThread();
		Durin::FlushRenderingCommands();
		EXPECT_TRUE(RetainedInput.expired());
		EXPECT_TRUE(UploadedResource->IsInitialized());
		EXPECT_NE(UploadedResource->GetTextureRHI_GameThread(), nullptr);
		UploadedResource->BeginRelease_GameThread();
		Durin::BeginCleanupRenderResource(Durin::FDeferredRenderResourceCleanup(std::move(UploadedResource)));
		Durin::FlushRenderingCommands();
		const auto StableReference = Texture->GetTextureReferenceRHI();
		Texture->UpdateResource();
		Durin::FlushRenderingCommands();
		ASSERT_NE(Texture->GetResource(), nullptr);
		ASSERT_TRUE(Texture->GetResource()->GetTextureRHI_GameThread());
		const auto CachedPlatformData = Texture->GetPlatformDataShared();
		Texture->ReleaseResource();
		EXPECT_EQ(Texture->GetResource(), nullptr);
		EXPECT_EQ(Texture->GetPlatformDataShared(), CachedPlatformData);
		EXPECT_EQ(Texture->GetTextureReferenceRHI(), StableReference);
		Durin::FlushRenderingCommands();
		EXPECT_EQ(Texture->GetResource(), nullptr);
		Texture->UpdateResource();
		Durin::FlushRenderingCommands();
		ASSERT_NE(Texture->GetResource(), nullptr);
		ASSERT_TRUE(Texture->GetResource()->GetTextureRHI_GameThread());
		EXPECT_EQ(Texture->GetPlatformDataShared(), CachedPlatformData);
		const auto OldSnapshot = Texture->GetResource()->GetTextureRHI_GameThread();
		ASSERT_TRUE(OldSnapshot);
		std::latch Blocked(1), Resume(1);
		Durin::EnqueueRenderCommand("HoldTextureAdmission", [&](Durin::FRHICommandListImmediate&) {
			Blocked.count_down(); Resume.wait();
			EXPECT_EQ(Texture->GetResource()->GetTextureRHI_RenderThread(), OldSnapshot);
		});
		Blocked.wait();
		Texture->UpdateResource(); // Accepted uploads execute and retire in queue order.
		InstallUpdateInput(*Texture, std::byte{0x22});
		Texture->UpdateResource();
		InstallUpdateInput(*Texture, std::byte{0x33});
		Texture->UpdateResource(); // C is the final allocation.
		EXPECT_TRUE(Texture->HasPendingRenderResourceInitialization());
		EXPECT_NE(Texture->GetResource(), nullptr); // RHI is not readable before initialization completes.
		Resume.count_down();
		Durin::FlushRenderingCommands();
		EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
		ASSERT_NE(Texture->GetResource(), nullptr);
		ASSERT_TRUE(Texture->GetResource()->GetTextureRHI_GameThread());
		const auto CompletedAllocation = Texture->GetResource()->GetTextureRHI_GameThread();
		Durin::ProcessThreadUntilIdle();
		EXPECT_EQ(Texture->GetResource()->GetTextureRHI_GameThread(), CompletedAllocation);
		EXPECT_EQ(Texture->GetTextureReferenceRHI(), StableReference);
		EXPECT_NE(Texture->GetResource(), nullptr);
		if constexpr (std::is_same_v<TTexture, Durin::DTextureCube>)
		{
			Durin::FByteBuffer Earlier, Latest;
			const auto Current = Texture->GetResource()->GetTextureRHI_GameThread();
			Durin::EnqueueRenderCommand("ReadOwnedTextureSnapshots", [OldSnapshot, Current, &Earlier, &Latest](Durin::FRHICommandListImmediate& Commands) {
				EXPECT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(Commands, OldSnapshot, 0, 0, Earlier));
				EXPECT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(Commands, Current, 0, 0, Latest));
			});
			Durin::FlushRenderingCommands();
			EXPECT_EQ(Earlier, Durin::FByteBuffer(4, std::byte{0x11}));
			EXPECT_EQ(Latest, Durin::FByteBuffer(4, std::byte{0x33}));
		}
		// Generic render-fence completion waits for queued updates
		// without executing unrelated GameThread callbacks.
		Durin::Tasks::FTaskEvent Gate("TextureResourceJoinIsolation");
		auto CallbackRan = std::make_shared<std::atomic_bool>(false);
		auto Unrelated = Durin::Tasks::Launch("TextureResourceJoinIsolation", [CallbackRan] { *CallbackRan = true; }, Gate, Durin::Tasks::ETaskPriority::Default, Durin::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		Gate.Trigger();
		Durin::FRenderCommandFence ResourceFence;
		Texture->UpdateResource();
		InstallUpdateInput(*Texture, std::byte{0x55});
		Texture->UpdateResource();
		ASSERT_TRUE(Texture->FinishCachePlatformData());
		ResourceFence.BeginFence();
		ResourceFence.Wait();
		EXPECT_FALSE(*CallbackRan);
		EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
		Texture->UpdateResource();
		ASSERT_TRUE(Texture->FinishCachePlatformData());
		ResourceFence.BeginFence();
		ResourceFence.Wait();
		const auto JoinedAllocation = Texture->GetResource()->GetTextureRHI_GameThread();
		ASSERT_TRUE(JoinedAllocation);
		Durin::ProcessThreadUntilIdle();
		EXPECT_TRUE(*CallbackRan);
		EXPECT_EQ(Texture->GetResource()->GetTextureRHI_GameThread(), JoinedAllocation); // Deferred callbacks cannot alter the completed allocation.
		EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
		// Direct source mutation invalidates both CPU and GPU data across every family.
		Texture->SetSource({});
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Texture->GetResource(), nullptr);
		Texture->UpdateResource();
		EXPECT_EQ(Texture->GetResource(), nullptr);
		Durin::FlushRenderingCommands();
		Durin::EnqueueRenderCommand("CheckInvalidSourceFallback", [StableReference](Durin::FRHICommandListImmediate&) {
			EXPECT_TRUE(StableReference->IsDefaultTexture());
			EXPECT_NE(StableReference->GetReferencedTexture_RenderThread(), nullptr);
		});
		Durin::FlushRenderingCommands();
		InstallUpdateInput(*Texture, std::byte{0x44});
		// Destruction retires the owned resource and its stable reference in order.
		Texture->UpdateResource();
		Durin::FlushRenderingCommands();
		Durin::RemoveFromRoot(Texture);
		Durin::MarkAsGarbage(Texture);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::FlushRenderingCommands();
		Durin::ProcessThreadUntilIdle();
	}
}

static void CheckOrderedTextureUpdates(bool bThreaded)
{
	Durin::Testing::FScopedEnvironmentVariable Mode("DURIN_RHI_EXECUTION", bThreaded ? "threaded" : "inline");
	constexpr Durin::Testing::FTaskEnvironmentOptions Options{.bGameThreadExecutor = true};
	std::optional<Durin::Testing::FScopedTaskEnvironment> Workers(std::in_place, Options);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(
		std::in_place, Durin::ERHIInitializationMode::Headless);
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	EXPECT_EQ(Durin::FRHICommandListImmediate::Get().IsRHIThreadEnabled(), bThreaded);
	Durin::InitRenderingThread();
	Durin::EnqueueRenderCommand("BeginOwnedTextureFrame", [](Durin::FRHICommandListImmediate& Commands) {
		Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
		Commands.GetExecutor().SubmitBeginFrame();
	});
	CheckTextureFamilyUpdateLifecycle<Durin::DTexture2D>();
	CheckTextureFamilyUpdateLifecycle<Durin::DTextureCube>();
	CheckTextureFamilyUpdateLifecycle<Durin::DVolumeTexture>();
	// BeginDestroy can retire the game-thread resource immediately. The asset must
	// survive the queued upload and final release before GC deletes its storage.
	std::latch Entered(1), Resume(1);
	Durin::EnqueueRenderCommand("BlockTextureDestruction", [&](Durin::FRHICommandListImmediate&) {
		Entered.count_down(); Resume.wait();
	});
	Entered.wait();
	// Copy the handle while reference initialization is still queued behind the gate.
	auto* Closing = Durin::NewObject<Durin::DTexture2D>();
	const Durin::FObjectKey Key(Closing);
	InstallUpdateInput(*Closing, std::byte{0x77});
	auto Pending = Closing->GetTextureReferenceRHI();
	EXPECT_TRUE(Pending);
	Closing->UpdateResource();
	EXPECT_EQ(Pending, Closing->GetTextureReferenceRHI());
	Durin::MarkAsGarbage(Closing);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone, false);
	Durin::FinalizeIncrementalReachabilityAnalysis();
	Durin::UnhashUnreachableObjects(false);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(Key), Closing);
	EXPECT_FALSE(Closing->IsReadyForFinishDestroy());
	Resume.count_down();
	Durin::EnqueueRenderCommand("CheckRetiredPendingReference", [Pending](Durin::FRHICommandListImmediate&) {
		ASSERT_TRUE(Pending);
		EXPECT_TRUE(Pending->IsDefaultTexture());
	});
	Durin::FlushRenderingCommands();
	Pending = nullptr;
	Durin::IncrementalPurgeGarbage(false);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(Key), nullptr);
	Durin::ProcessThreadUntilIdle();
	// Only inline replay can outlive the scheduler that owns the named RHI thread.
	if (!bThreaded)
	{
		// GPU updates and retirement remain operational after task admission closes.
		auto* Draining = Durin::NewObject<Durin::DTexture2D>();
		Durin::AddToRoot(Draining);
		InstallUpdateInput(*Draining, std::byte{0x55});
		Draining->UpdateResource();
		Draining->UpdateResource();
		Durin::FlushRenderingCommands();
		Workers.reset();
		EXPECT_FALSE(Draining->HasPendingRenderResourceInitialization());
		ASSERT_NE(Draining->GetResource(), nullptr);
		ASSERT_TRUE(Draining->GetResource()->GetTextureRHI_GameThread());
		{
			const auto BeforeOfflineUpdate = Draining->GetResource()->GetTextureRHI_GameThread();
			InstallUpdateInput(*Draining, std::byte{0x56});
			Draining->UpdateResource();
			Durin::FlushRenderingCommands();
			EXPECT_NE(Draining->GetResource(), nullptr);
			EXPECT_NE(Draining->GetResource()->GetTextureRHI_GameThread(), BeforeOfflineUpdate);
		}
		Durin::RemoveFromRoot(Draining);
		Durin::MarkAsGarbage(Draining);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::FlushRenderingCommands();

		Workers.emplace(Options);
		auto* Canceled = Durin::NewObject<Durin::DTexture2D>();
		Durin::AddToRoot(Canceled);
		InstallUpdateInput(*Canceled, std::byte{0x66});
		Canceled->UpdateResource();
		Workers.reset();
		Durin::FlushRenderingCommands();
		ASSERT_NE(Canceled->GetResource(), nullptr);
		ASSERT_TRUE(Canceled->GetResource()->GetTextureRHI_GameThread());
		Canceled->UpdateResource();
		Durin::FlushRenderingCommands();
		EXPECT_NE(Canceled->GetResource(), nullptr);
		Durin::RemoveFromRoot(Canceled);
		Durin::MarkAsGarbage(Canceled);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		Durin::FlushRenderingCommands();
		Workers.emplace(Options);
	}
	Durin::EnqueueRenderCommand("EndOwnedTextureFrame", [](Durin::FRHICommandListImmediate& Commands) {
		Commands.GetExecutor().SubmitEndFrame();
	});
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	auto* Rejected = Durin::NewObject<Durin::DTexture2D>();
	InstallUpdateInput(*Rejected, std::byte{0x44});
	Rejected->UpdateResource();
	Durin::ProcessThreadUntilIdle();
	EXPECT_EQ(Rejected->GetResource(), nullptr);
	EXPECT_FALSE(Rejected->HasPendingRenderResourceInitialization());
	Durin::MarkAsGarbage(Rejected);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::FRHICommandListImmediate::Get().SwitchPipeline(Durin::ERHIPipeline::None);
	DeviceScope.reset();
}

TEST(FTextureResourceLifetimeIntegrationTests, OrderedUpdatesPublishAndRetireAcrossAllFamiliesWithoutHandoffs)
{
	CheckOrderedTextureUpdates(true);
}

TEST(FTextureResourceLifetimeIntegrationTests, InlineUpdatesSurviveTaskSchedulerShutdown)
{
	CheckOrderedTextureUpdates(false);
}
