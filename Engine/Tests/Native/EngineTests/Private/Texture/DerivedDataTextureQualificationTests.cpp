#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "DerivedDataRequestOwner.h"
#include "Texture/Texture2DBuildDiagnostics.h"
#include "Modules/ModuleTestSupport.h"
#include "Modules/ModuleManager.h"
#include "Misc/Paths.h"
#include "NativeTestSupport.h"
#include "TextureDDSFixtures.h"
#include "NativeQualificationSupport.h"
#include "DerivedDataBuildTestSupport.h"
#include "Texture/Texture2DBuild.h"
#include "Texture/TextureCubeBuild.h"
#include "Texture/TextureSource.h"
#include "Texture/VolumeTextureBuild.h"
#include "Texture/ITextureCompressorModule.h"
#include "Texture/Texture2DBuildOperations.h"
#include "Texture/TextureCubeBuildOperations.h"
#include "Texture/TextureCubeBuilder.h"
#include "Texture/VolumeTextureBuildOperations.h"
#include "Texture/TextureDerivedData.h"
#include "Runtime/Engine/Private/Texture/TextureBuildInternal.h"
#include "Runtime/Engine/Private/Texture/TextureDerivedDataBuild.h"
#include <gtest/gtest.h>
#ifdef _WIN32
#include "Windows/WindowsPlatform.h"
#include <psapi.h>
#endif

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment> Environments;
}

namespace
{
	using namespace Durin;

	// Executes the real recipes through the production module interface, observing
	// their returned allocations. Comparing them to the eventual product measures
	// payload copies after the recipe; it does not count recipe scratch or codecs.
	class FObservedTextureCompressorModule final : public ITextureCompressorModule
	{
	public:
		std::vector<FByteView> ReturnedBlocks;
		uint64 BuildCalls = 0;
		std::function<void()> OnRecipeCompleted;
		auto ResetObservation() -> void { ReturnedBlocks.clear(); BuildCalls = 0; }
		auto GetBuildVersion(ETextureBuildKind Kind) const -> uint64 override
		{
			const auto Index = static_cast<size_t>(Kind);
			return Index < Versions.size() ? Versions[Index] : 0;
		}
		// This observing implementation has its own stable identities, distinct from the built-in module.
		const std::array<uint64, 3> Versions{0x1234000000000001ull, 0x1234000000000002ull, 0x1234000000000003ull};
		auto Observe(const FTexturePlatformData& Platform) -> void
		{
			for (const auto& Mip : Platform.Mips) ReturnedBlocks.emplace_back(Mip.Pixels);
		}
		auto BuildTexture2D(const FTexture2DBuildInput& Request)
			-> std::expected<FTexturePlatformData, std::string> override
		{
			++BuildCalls;
			auto Built = Durin::BuildTexture2D(Request);
			if (Built)
			{
				Observe(*Built);
				if (OnRecipeCompleted) OnRecipeCompleted();
			}
			return Built;
		}
		auto ValidateTextureCubePanorama(const FTextureCubePanoramaBuildInput& Input) const -> std::string override
		{
			return TextureCubeBuilder::ValidatePanorama(Input);
		}
		auto BuildTextureCube(const FTextureCubeBuildInput& Request)
			-> std::expected<FTextureCubePlatformData, std::string> override
		{
			++BuildCalls;
			auto Built = Durin::BuildTextureCube(Request);
			if (Built)
			{
				for (const auto& Face : Built->Faces) Observe(Face);
				if (OnRecipeCompleted) OnRecipeCompleted();
			}
			return Built;
		}
		auto BuildVolumeTexture(const FVolumeTextureBuildInput& Request)
			-> std::expected<FVolumeTexturePlatformData, std::string> override
		{
			++BuildCalls;
			auto Built = Durin::BuildVolumeTexture(Request);
			if (Built)
			{
				for (const auto& Mip : Built->Mips) ReturnedBlocks.emplace_back(Mip.Voxels);
				if (OnRecipeCompleted) OnRecipeCompleted();
			}
			return Built;
		}
		auto CountTransferBytes(std::span<const FByteView> FinalBlocks) const -> uint64
		{
			if (!BuildCalls) return 0;
			EXPECT_EQ(FinalBlocks.size(), ReturnedBlocks.size());
			uint64 CopiedBytes = 0;
			for (size_t Index = 0; Index < FinalBlocks.size(); ++Index)
				if (Index >= ReturnedBlocks.size() || ReturnedBlocks[Index].data() != FinalBlocks[Index].data()
					|| ReturnedBlocks[Index].size() != FinalBlocks[Index].size()) CopiedBytes += FinalBlocks[Index].size();
			return CopiedBytes;
		}
	};

	struct FTextureBaselineValue
	{
		FXxHash128 Hash;
		uint64 Bytes = 0;
		bool bHit = false;
		uint64 SourceRequests = 0;
		bool bSourceProbe = false;
		uint64 TransferCopiedBytes = 0;
	};

	// Source preparation is outside the measured interval. Each round has a
	// fresh cache root; the immediately following call must be a real DDC hit.
	class FDerivedDataTextureQualificationTests : public testing::Test
	{
	protected:
		std::string PreviousRoot;
		std::filesystem::path Root;
		std::unique_ptr<Testing::FQualificationLogSession> Log;
		FObservedTextureCompressorModule* Provider = nullptr;
		auto SetUp() -> void override
		{
			PreviousRoot = FPaths::DerivedDataCacheDir();
			Root = Testing::CreateTestFixtureDirectory("DerivedDataTextureBaseline");
			Log = std::make_unique<Testing::FQualificationLogSession>((Root / "Logs").generic_string());
			ASSERT_TRUE(Log->IsStarted());
			static auto* Installed = static_cast<FObservedTextureCompressorModule*>(FModuleTestHarness::InstallStartedModule(
				FName("TextureCompressor"), std::make_unique<FObservedTextureCompressorModule>()));
			Provider = Installed;
			ASSERT_NE(Provider, nullptr);
			ASSERT_EQ(ITextureCompressorModule::Get(), Provider);
			FModuleManager::Get().LoadModuleChecked("MeshBuilder");
		}
		auto TearDown() -> void override
		{
			if (Provider) Provider->OnRecipeCompleted = {};
			FPaths::SetDerivedDataCacheDir(PreviousRoot);
			Log.reset();
			Testing::RemoveTestWorkDirectory(Root);
		}
		auto CheckCancellation(std::string_view Fixture, const DerivedData::FBuildDefinition& Definition,
			std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver) -> void
		{
			FPaths::SetDerivedDataCacheDir((Root / Fixture).generic_string());
			Provider->ResetObservation();
			DerivedData::FRequestOwner Owner;
			std::jthread Canceler;
			Provider->OnRecipeCompleted = [&] {
				Canceler = std::jthread([&] { Owner.Cancel(); });
				while (!Owner.IsCanceled()) std::this_thread::yield();
			};
			auto Session = DerivedData::GetBuild().CreateSession("Fixture", Resolver);
			std::optional<DerivedData::FBuildCompleteParams> Result;
			Session.Build(Definition, {}, {}, Owner, [&](auto Value) { Result = std::move(Value); });
			Owner.Wait();
			ASSERT_TRUE(Result);
			const auto& Canceled = *Result;
			EXPECT_EQ(Canceled.Status, DerivedData::EStatus::Canceled);
			EXPECT_TRUE(Canceled.Output.IsValid());
			EXPECT_EQ(Provider->BuildCalls, 1u);
			EXPECT_FALSE(Provider->ReturnedBlocks.empty());

			Provider->OnRecipeCompleted = {};
			auto Retried = TexturePrivate::Build(Definition, std::move(Resolver));
			ASSERT_EQ(Retried.Ddc.Status, DerivedData::EStatus::Ok);
			EXPECT_TRUE(Retried.Ddc.Output.IsValid());
			EXPECT_EQ(Provider->BuildCalls, 2u);
		}
		template<typename TBuild>
		auto Measure(std::string_view Fixture, TBuild&& Build, const std::function<void()>& Prepare = {}) -> void
		{
			std::array<std::vector<double>, 3> Samples;
			std::array<uint64, 3> PeakIncrease{}, PeakAllocated{}, SourceRequests{};
			bool bAllocationSampleAvailable = false;
			std::optional<FTextureBaselineValue> Reference;
			for (uint32 Round = 0; Round < 4; ++Round)
			{
				FPaths::SetDerivedDataCacheDir((Root / std::to_string(Round)).generic_string());
				for (uint32 Warm = 0; Warm < 3; ++Warm)
				{
					if (Warm == 2) FPaths::SetDerivedDataCacheDir((Root / std::to_string(Round) / "NoWrite").generic_string());
					if (Prepare) Prepare();
					Provider->ResetObservation();
					Testing::FQualificationAllocationSampler Allocations;
					const auto Start = std::chrono::steady_clock::now();
					auto Value = Build(Warm != 2);
					const auto End = std::chrono::steady_clock::now();
					const auto Allocation = Allocations.Finish();
					ASSERT_TRUE(Value);
					ASSERT_EQ(Value->bHit, Warm == 1);
					EXPECT_EQ(Provider->BuildCalls, Warm == 1 ? 0u : 1u);
					EXPECT_EQ(Value->TransferCopiedBytes, 0u);
					ASSERT_GT(Value->Bytes, 0u);
					if (Reference)
					{
						EXPECT_EQ(Value->Hash, Reference->Hash);
						EXPECT_EQ(Value->Bytes, Reference->Bytes);
					}
					else Reference = *Value;
					if (Round)
					{
						Samples[Warm].push_back(std::chrono::duration<double, std::milli>(End - Start).count());
						PeakIncrease[Warm] = std::max(PeakIncrease[Warm], Allocation.GetPeakIncrease());
						PeakAllocated[Warm] = std::max(PeakAllocated[Warm], Allocation.PeakBytes);
						SourceRequests[Warm] = std::max(SourceRequests[Warm], Value->SourceRequests);
						bAllocationSampleAvailable = Allocation.bAvailable;
					}
				}
			}
			for (auto& Values : Samples) std::ranges::sort(Values);
			std::cout << "derived_data_texture fixture=" << Fixture
				<< " cold_median_ms=" << Samples[0][1] << " warm_median_ms=" << Samples[1][1]
				<< " no_write_median_ms=" << Samples[2][1]
				<< " output_bytes=" << Reference->Bytes << " output_hash=" << Reference->Hash.ToString()
				<< " cold_source_requests=" << SourceRequests[0] << " warm_source_requests=" << SourceRequests[1]
				<< " source_request_probe=" << Reference->bSourceProbe
				<< " allocation_sample_available=" << bAllocationSampleAvailable
				<< " cold_sampled_zone_peak_bytes=" << PeakAllocated[0] << " warm_sampled_zone_peak_bytes=" << PeakAllocated[1]
				<< " cold_sampled_zone_increase_bytes=" << PeakIncrease[0] << " warm_sampled_zone_increase_bytes=" << PeakIncrease[1]
				<< " no_write_sampled_zone_increase_bytes=" << PeakIncrease[2]
				<< " recipe_to_product_copied_bytes=0 warmup_rounds=1 measured_rounds=3 includes_output_hash=true" << std::endl;
		}
	};

	auto MakePixels(uint32 Bytes) -> FByteBuffer
	{
		FByteBuffer Result(Bytes);
		uint32 Random = 12345;
		for (auto& Byte : Result)
		{
			Random = Random * 1664525u + 1013904223u;
			Byte = static_cast<std::byte>(Random >> 24);
		}
		return Result;
	}

	auto HashMips(const FTexturePlatformData& Data, FXxHash128Builder& Hash) -> uint64
	{
		uint64 Bytes = 0;
		for (const auto& Mip : Data.Mips) { Hash.Update(Mip.Pixels); Bytes += Mip.Pixels.size(); }
		return Bytes;
	}
}

TEST_F(FDerivedDataTextureQualificationTests, RetainedDDSSeparatesEquivalentStreamsAndSkipsEncoding)
{
	FPaths::SetDerivedDataCacheDir((Root / "Blocks").generic_string());
	Provider->ResetObservation();
	FXxHash128 Identity{};
	for (uint8 Marker : {1, 2})
	{
		FByteBuffer Blocks(24);
		// Only endpoint zero is referenced. Changing endpoint one preserves every decoded pixel.
		Blocks[2] = std::byte{Marker};
		auto Source = FTextureSource::FromDDS2D(FSharedByteBuffer::Take(
			Testing::MakeTextureDDS(71, 4, 4, 3, Blocks)), true);
		ASSERT_TRUE(Source);
		if (!Identity.IsZero()) EXPECT_EQ(Source->GetIdentity(), Identity);
		Identity = Source->GetIdentity();
		auto* Field = FTextureSource::StaticStruct()->FindPropertyByName("RetainedDDS");
		ASSERT_TRUE(Field);
		auto& Attachments = *Field->ContainerPtrToValuePtr<std::vector<FRetainedTextureDDS>>(&*Source);
		ASSERT_EQ(Attachments.size(), 1u);
		auto Probe = Testing::AttachBuildSourceReadProbe(Attachments.front(), Attachments.front().File, "File");
		ASSERT_TRUE(Probe);
		auto Request = MakeTexture2DBuildRequest(*Source, {.bSRGB = false});
		ASSERT_TRUE(Request);
		for (int Pass = 0; Pass < 2; ++Pass)
		{
			auto Built = BuildTexture2DPlatformData(*Request);
			ASSERT_TRUE(Built) << FormatTexture2DBuildError(Built.error());
			ASSERT_EQ(Built->Mips.size(), 3u);
			EXPECT_EQ(Built->Mips.front().Pixels[2], std::byte{Marker});
			EXPECT_EQ(Provider->BuildCalls, 0u);
			// Verify before lookup on every build. A miss consumes that same buffer.
			EXPECT_EQ(Probe->GetReadStats().RequestCount, Pass + 1);
		}
	}
}

TEST_F(FDerivedDataTextureQualificationTests, DDSFallbackUsesDecodedRecipe)
{
	FPaths::SetDerivedDataCacheDir((Root / "Fallback").generic_string());
	const auto Bytes = FSharedByteBuffer::Take(Testing::MakeTextureDDS(71, 4, 4, 3, FByteBuffer(24)));
	for (const auto& Settings : {FTexture2DBuildSettings{.bSRGB = true},
		FTexture2DBuildSettings{.Usage = ETextureUsage::DataMask, .bSRGB = false},
		FTexture2DBuildSettings{.AlphaMipMode = ETextureAlphaMipMode::PreserveCoverage, .bSRGB = false},
		FTexture2DBuildSettings{.MaxResolution = 2, .bSRGB = false}})
	{
		Provider->ResetObservation();
		for (bool Retain : {true, false})
		{
			auto Source = FTextureSource::FromDDS2D(Bytes, Retain);
			ASSERT_TRUE(Source);
			auto Request = MakeTexture2DBuildRequest(*Source, Settings);
			ASSERT_TRUE(Request);
			auto Built = BuildTexture2DPlatformData(*Request);
			ASSERT_TRUE(Built) << FormatTexture2DBuildError(Built.error());
			EXPECT_EQ(Provider->BuildCalls, 1u);
		}
	}
}

TEST_F(FDerivedDataTextureQualificationTests, TamperedRetainedBytesFailBeforeWarmCacheLookup)
{
	FPaths::SetDerivedDataCacheDir((Root / "Tamper").generic_string());
	auto Storage = std::make_shared<FByteBuffer>(Testing::MakeTextureDDS(71, 4, 4, 3, FByteBuffer(24)));
	auto Source = FTextureSource::FromDDS2D(FSharedByteBuffer::Share(Storage), true);
	ASSERT_TRUE(Source);
	auto Request = MakeTexture2DBuildRequest(*Source, {.bSRGB = false});
	ASSERT_TRUE(Request);
	ASSERT_TRUE(BuildTexture2DPlatformData(*Request));
	Storage->back() ^= std::byte{1};
	auto Corrupt = BuildTexture2DPlatformData(*Request);
	ASSERT_FALSE(Corrupt);
	EXPECT_NE(FormatTexture2DBuildError(Corrupt.error()).find("integrity"), std::string::npos);
}

TEST_F(FDerivedDataTextureQualificationTests, IncompleteDDSGeneratesMissingLevels)
{
	FPaths::SetDerivedDataCacheDir((Root / "BaseOnly").generic_string());
	auto Source = FTextureSource::FromDDS2D(FSharedByteBuffer::Take(
		Testing::MakeTextureDDS(71, 4, 4, 1, FByteBuffer(8))), true);
	ASSERT_TRUE(Source);
	auto Request = MakeTexture2DBuildRequest(*Source, {.bSRGB = false});
	ASSERT_TRUE(Request);
	Provider->ResetObservation();
	auto Built = BuildTexture2DPlatformData(*Request);
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built->Mips.size(), 3u);
	EXPECT_EQ(Provider->BuildCalls, 1u);
}

TEST_F(FDerivedDataTextureQualificationTests, BoundedDDSWorkingSet)
{
	FPaths::SetDerivedDataCacheDir((Root / "BoundedDDS").generic_string());
	constexpr uint32 Size = 2048;
	uint64 Output = 0;
	for (uint32 N = Size; N; N >>= 1) Output += uint64((N + 3) / 4) * ((N + 3) / 4) * 8;
	auto Bytes = FSharedByteBuffer::Take(Testing::MakeTextureDDS(71, Size, Size, 12, FByteBuffer(Output)));
	Testing::FQualificationAllocationSampler Sampler;
	auto Source = FTextureSource::FromDDS2D(Bytes, true);
	ASSERT_TRUE(Source);
	auto Request = MakeTexture2DBuildRequest(*Source, {.bSRGB = false});
	ASSERT_TRUE(Request);
	auto Product = BuildTexture2DPlatformData(*Request);
	const auto Allocation = Sampler.Finish();
	ASSERT_TRUE(Product);
	std::cout << "DDS captured_shared_with_retained=" << Bytes.GetSize()
		<< " stored=" << Source->GetBulkData().GetPayloadSize() << " decoded=" << Source->GetDecodedPayloadSize()
		<< " output=" << Output << " sampled_peak_increase=" << Allocation.GetPeakIncrease()
		<< " available=" << Allocation.bAvailable << std::endl;
	if (Allocation.bAvailable) EXPECT_LT(Allocation.GetPeakIncrease() + Bytes.GetSize(), 1ull << 30);
#ifdef _WIN32
	// Run this case alone for a conservative process-wide upper bound including capture and codec scratch.
	PROCESS_MEMORY_COUNTERS Counters{};
	ASSERT_TRUE(K32GetProcessMemoryInfo(GetCurrentProcess(), &Counters, sizeof(Counters)));
	std::cout << "DDS process_peak_commit=" << Counters.PeakPagefileUsage << std::endl;
#endif
}

TEST_F(FDerivedDataTextureQualificationTests, CancellationDiscardsCompletedRecipeProduct)
{
	auto Image = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, MakePixels(4 * 4 * 4));
	ASSERT_TRUE(Image);
	const auto View = Image->GetView();
	auto Source = PrepareTexture2DSourceMipChain(std::span(&View, 1), 4, 1);
	ASSERT_TRUE(Source);
	const auto Request = MakeTexture2DBuildRequest(*Source);
	ASSERT_TRUE(Request);
	FPaths::SetDerivedDataCacheDir((Root / "CanceledRecipe").generic_string());
	Provider->ResetObservation();
	DerivedData::FRequestOwner Owner;
	// Cancellation arrives after the synchronous recipe has produced valid data.
	std::jthread Canceler;
	Provider->OnRecipeCompleted = [&] {
		Canceler = std::jthread([&] { Owner.Cancel(); });
		while (!Owner.IsCanceled()) std::this_thread::yield();
	};
	const auto Built = BuildTexture2DPlatformData(*Request, &Owner);
	ASSERT_FALSE(Built);
	EXPECT_EQ(Built.error().Code, ETexture2DBuildError::Cancelled);
	EXPECT_EQ(Provider->BuildCalls, 1u);
	EXPECT_FALSE(Provider->ReturnedBlocks.empty());

	// Cancellation reaches the DDC owner before store; retry executes the recipe again.
	Provider->OnRecipeCompleted = {};
	const auto Rebuilt = BuildTexture2DPlatformData(*Request);
	ASSERT_TRUE(Rebuilt);
	EXPECT_TRUE(Rebuilt->IsValid());
	EXPECT_EQ(Provider->BuildCalls, 2u);
}

TEST_F(FDerivedDataTextureQualificationTests, CubeCancellationDiscardsCompletedRecipeProduct)
{
	FTextureCubeFaceImages Faces;
	for (auto& Face : Faces.Faces)
	{
		auto Image = Image::FImage::TryCreate({.Width = 2, .Height = 2,
			.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(16, std::byte{255}));
		ASSERT_TRUE(Image);
		Face = std::move(*Image);
	}
	Faces.SourceChannelCount = 4;
	FTextureSource Source;
	ASSERT_TRUE(Source.InitCube(Faces));
	auto Definition = TexturePrivate::MakeTextureCubeSessionDefinition({
		.CanonicalSourceIdentity = Source.GetIdentity(), .bSRGB = false,
		.BuilderVersion = Provider->GetBuildVersion(ETextureBuildKind::TextureCube),
		.TargetPlatform = ECookTargetPlatform::Win64, .TargetProfile = ECookTargetProfile::Game});
	ASSERT_TRUE(Definition);
	CheckCancellation("CanceledCube", *Definition, TexturePrivate::MakeTextureCubeInputResolver(Source));
}

TEST_F(FDerivedDataTextureQualificationTests, VolumeCancellationDiscardsCompletedRecipeProduct)
{
	FVolumeTextureSourceData Voxels{.Width = 2, .Height = 2, .Depth = 2};
	ASSERT_TRUE(Voxels.SetVoxelBytes(FByteBuffer(8, std::byte{42})));
	auto Source = PrepareVolumeTextureSource(Voxels);
	ASSERT_TRUE(Source);
	const FVolumeTextureBuildRequest Request{.Source = std::move(*Source)};
	auto Definition = TexturePrivate::PrepareVolumeDefinition(Request);
	ASSERT_TRUE(Definition);
	CheckCancellation("CanceledVolume", *Definition, TexturePrivate::MakeVolumeTextureInputResolver(Request.Source));
}

TEST_F(FDerivedDataTextureQualificationTests, Texture2DColdAndWarm)
{
	auto Image = Image::FImage::TryCreate({.Width = 1024, .Height = 1024,
		.Format = Image::ERawImageFormat::RGBA8}, MakePixels(1024 * 1024 * 4));
	ASSERT_TRUE(Image);
	const auto View = Image->GetView();
	auto Source = PrepareTexture2DSourceMipChain(std::span(&View, 1), 4, 1);
	ASSERT_TRUE(Source);
	Source->ReleaseSourceMemory();
	const auto Probe = Testing::AttachBuildSourceReadProbe(*Source, Source->GetBulkData(), "Payload");
	ASSERT_TRUE(Probe);
	const auto Request = MakeTexture2DBuildRequest(*Source, {.Usage = ETextureUsage::DataMask});
	ASSERT_TRUE(Request);
	Measure("2d-1024-rgba8-bc7", [&](bool bWrite) -> std::optional<FTextureBaselineValue> {
		auto Effective = *Request;
		Effective.bPersistDerivedData = bWrite;
		const auto Before = Probe->GetReadStats().RequestCount;
		const auto Product = BuildTexture2DPlatformData(Effective);
		if (!Product) return {};
		FXxHash128Builder Hash;
		const auto Bytes = HashMips(*Product, Hash);
		const bool bHit = Provider->BuildCalls == 0;
		const auto Requests = Probe->GetReadStats().RequestCount - Before;
		EXPECT_EQ(Requests, bHit ? 0u : 1u);
		std::vector<FByteView> Blocks;
		for (const auto& Mip : Product->Mips) Blocks.emplace_back(Mip.Pixels);
		return FTextureBaselineValue{Hash.Finalize(), Bytes, bHit, Requests, true, Provider->CountTransferBytes(Blocks)};
	}, [&] { Request->Source.ReleaseSourceMemory(); });
}

TEST_F(FDerivedDataTextureQualificationTests, CubeImportColdAndWarm)
{
	FTextureCubeFaceImages Faces;
	for (auto& Face : Faces.Faces)
	{
		auto Image = Image::FImage::TryCreate({.Width = 256, .Height = 256,
			.Format = Image::ERawImageFormat::RGBA8}, MakePixels(256 * 256 * 4));
		ASSERT_TRUE(Image);
		Face = std::move(*Image);
	}
	Faces.SourceChannelCount = 4;
	FTextureCubeBuildRequest Request{.Input = FTextureCubeFacesBuildInput{std::cref(Faces)}};
	Measure("cube-6x256-rgba8", [&](bool bWrite) -> std::optional<FTextureBaselineValue> {
		Request.bPersistDerivedData = bWrite;
		auto Built = BuildTextureCubeDetached(Request);
		if (!Built) return {};
		FXxHash128Builder Hash;
		uint64 Bytes = 0;
		for (const auto& Face : Built->Faces) Bytes += HashMips(Face, Hash);
		std::vector<FByteView> Blocks;
		for (const auto& Face : Built->Faces)
			for (const auto& Mip : Face.Mips) Blocks.emplace_back(Mip.Pixels);
		return FTextureBaselineValue{Hash.Finalize(), Bytes,
			Provider->BuildCalls == 0, 0, false, Provider->CountTransferBytes(Blocks)};
	});
}

TEST_F(FDerivedDataTextureQualificationTests, CubeCapturedSourceColdAndWarm)
{
	FTextureCubeFaceImages Faces;
	for (auto& Face : Faces.Faces)
	{
		auto Image = Image::FImage::TryCreate({.Width = 256, .Height = 256,
			.Format = Image::ERawImageFormat::RGBA8}, MakePixels(256 * 256 * 4));
		ASSERT_TRUE(Image);
		Face = std::move(*Image);
	}
	Faces.SourceChannelCount = 4;
	FTextureSource Source;
	ASSERT_TRUE(Source.InitCube(Faces));
	Source.ReleaseSourceMemory();
	const auto Probe = Testing::AttachBuildSourceReadProbe(Source, Source.GetBulkData(), "Payload");
	ASSERT_TRUE(Probe);
	Measure("cube-captured-6x256-rgba8", [&](bool bWrite) -> std::optional<FTextureBaselineValue> {
		const auto Before = Probe->GetReadStats().RequestCount;
		auto Built = TexturePrivate::BuildTextureCubeSource({Source, false, 0, 0.0f, ETextureCubeOutput::LDR},
			ECookTargetPlatform::Win64, ECookTargetProfile::Game, bWrite);
		if (!Built) { ADD_FAILURE() << Built.error().Diagnostic; return {}; }
		FXxHash128Builder Hash;
		uint64 Bytes = 0;
		std::vector<FByteView> Blocks;
		for (const auto& Face : (*Built)->Faces)
		{
			Bytes += HashMips(Face, Hash);
			for (const auto& Mip : Face.Mips) Blocks.emplace_back(Mip.Pixels);
		}
		const bool bHit = Provider->BuildCalls == 0;
		const auto Requests = Probe->GetReadStats().RequestCount - Before;
		EXPECT_EQ(Requests, bHit ? 0u : 1u);
		return FTextureBaselineValue{Hash.Finalize(), Bytes, bHit, Requests, true, Provider->CountTransferBytes(Blocks)};
	}, [&] { Source.ReleaseSourceMemory(); });
}

TEST_F(FDerivedDataTextureQualificationTests, CubeCapturedPanoramaColdAndWarm)
{
	constexpr uint32 Width = 512, Height = 256;
	FByteBuffer Pixels(Width * Height * 4 * sizeof(float));
	for (uint32 Index = 0; Index < Width * Height; ++Index)
	{
		const std::array<float, 4> Pixel{static_cast<float>(Index % Width) / Width,
			static_cast<float>(Index / Width) / Height, 2.0f, 1.0f};
		std::memcpy(Pixels.data() + Index * sizeof(Pixel), Pixel.data(), sizeof(Pixel));
	}
	auto Panorama = Image::FImage::TryCreate({.Width = Width, .Height = Height,
		.Format = Image::ERawImageFormat::RGBA32F, .GammaSpace = Image::EImageGammaSpace::Linear}, std::move(Pixels));
	ASSERT_TRUE(Panorama);
	auto Check = [&](const char* Name, const Image::FImage& Image, ETextureCubeOutput Output) {
		FTextureSource Source;
		ASSERT_TRUE(Source.InitLongLatCube(Image.GetView(), 4));
		Source.ReleaseSourceMemory();
		const auto Probe = Testing::AttachBuildSourceReadProbe(Source, Source.GetBulkData(), "Payload");
		ASSERT_TRUE(Probe);
		Measure(Name, [&](bool bWrite) -> std::optional<FTextureBaselineValue> {
			const auto Before = Probe->GetReadStats().RequestCount;
			auto Built = TexturePrivate::BuildTextureCubeSource({Source, Output == ETextureCubeOutput::LDR, 128, 0.0f, Output},
				ECookTargetPlatform::Win64, ECookTargetProfile::Game, bWrite);
			if (!Built) { ADD_FAILURE() << Built.error().Diagnostic; return {}; }
			FXxHash128Builder Hash;
			uint64 Bytes = 0;
			std::vector<FByteView> Blocks;
			for (const auto& Face : (*Built)->Faces)
			{
				Bytes += HashMips(Face, Hash);
				for (const auto& Mip : Face.Mips) Blocks.emplace_back(Mip.Pixels);
			}
			const bool bHit = Provider->BuildCalls == 0;
			const auto Requests = Probe->GetReadStats().RequestCount - Before;
			EXPECT_EQ(Requests, bHit ? 0u : 1u);
			return FTextureBaselineValue{Hash.Finalize(), Bytes, bHit, Requests, true, Provider->CountTransferBytes(Blocks)};
		}, [&] { Source.ReleaseSourceMemory(); });
	};
	Check("cube-captured-panorama-512x256-rgba32f", *Panorama, ETextureCubeOutput::HDR);
	Check("cube-captured-panorama-512x256-tonemapped", *Panorama, ETextureCubeOutput::LDR);
	auto LDR = Image::FImage::TryCreate({.Width = Width, .Height = Height,
		.Format = Image::ERawImageFormat::RGBA8, .GammaSpace = Image::EImageGammaSpace::SRGB},
		FByteBuffer(Width * Height * 4, std::byte{255}));
	ASSERT_TRUE(LDR);
	Check("cube-captured-panorama-512x256-rgba8", *LDR, ETextureCubeOutput::LDR);
}

TEST_F(FDerivedDataTextureQualificationTests, VolumeColdAndWarm)
{
	FVolumeTextureSourceData Input{.Width = 64, .Height = 64, .Depth = 64};
	ASSERT_TRUE(Input.SetVoxelBytes(MakePixels(64 * 64 * 64)));
	auto Source = PrepareVolumeTextureSource(Input);
	ASSERT_TRUE(Source);
	Source->ReleaseSourceMemory();
	const auto Probe = Testing::AttachBuildSourceReadProbe(*Source, Source->GetBulkData(), "Payload");
	ASSERT_TRUE(Probe);
	const FVolumeTextureBuildRequest Request{.Source = std::move(*Source)};
	Measure("volume-64x64x64-r8", [&](bool bWrite) -> std::optional<FTextureBaselineValue> {
		auto Effective = Request;
		Effective.bPersistDerivedData = bWrite;
		const auto Before = Probe->GetReadStats().RequestCount;
		auto Built = BuildVolumeTextureDetached(Effective);
		if (!Built) return {};
		FXxHash128Builder Hash;
		uint64 Bytes = 0;
		for (const auto& Mip : Built->Mips) { Hash.Update(Mip.Voxels); Bytes += Mip.Voxels.size(); }
		const bool bHit = Provider->BuildCalls == 0;
		const auto Requests = Probe->GetReadStats().RequestCount - Before;
		EXPECT_EQ(Requests, bHit ? 0u : 1u);
		std::vector<FByteView> Blocks;
		for (const auto& Mip : Built->Mips) Blocks.emplace_back(Mip.Voxels);
		return FTextureBaselineValue{Hash.Finalize(), Bytes, bHit, Requests, true, Provider->CountTransferBytes(Blocks)};
	}, [&] { Request.Source.ReleaseSourceMemory(); });
}
