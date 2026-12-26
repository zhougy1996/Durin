#include "NativeDObjectTestSupport.h"
#include "NativeRenderingThreadEnvironment.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "Texture/Texture2D.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "TextureTestSupport.h"
#include "TextureDDSFixtures.h"
#include "AssetImportTask.h"
#include "Asset/AssetImportData.h"
#include "DObject/Package.h"
#include "AssetForge/Builtins/TextureCubeFactory.h"
#include "AssetForge/Builtins/VolumeTextureFactory.h"
#include "DObject/DObjectArray.h"
#include "Misc/ScopedSlowTask.h"
#include "Import/EditorReimportHandler.h"
#include "Misc/FileHelper.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Class.h"
#include "DObject/PropertyChange.h"
#include "DObject/ObjectLifecycle.h"
#include "Texture/Texture2DRenderResource.h"
#include "Texture/Texture2DCompilationTestSupport.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureCubeRenderResource.h"
#include "RenderResource.h"
#include "RHITextureReference.h"
#include "Texture/VolumeTexture.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include <latch>

static_assert(std::is_base_of_v<
	Durin::FTextureResource, Durin::FTexture2DResource>);
static_assert(std::is_base_of_v<
	Durin::FTextureResource, Durin::FTextureCubeResource>);

namespace
{
	auto MakeSingleMipPlatformData() -> Durin::FTexturePlatformData
	{
		Durin::FTexturePlatformData Result;
		Result.PixelFormat = Durin::EPixelFormat::BC1_UNORM;
		const Durin::FPixelFormatLayout Layout =
			Durin::GetPixelFormatLayout(Result.PixelFormat, 1, 1);
		Durin::FTexture2DMipData& Mip = Result.Mips.emplace_back();
		Mip.Width = 1;
		Mip.Height = 1;
		Mip.RowPitch = static_cast<uint32>(Layout.RowPitch);
		Mip.Pixels = Durin::FSharedByteBuffer::Take(Durin::FByteBuffer(static_cast<size_t>(Layout.DataSize)));
		return Result;
	}
}

TEST(FTexture2DTests, RejectsUnsupportedSourceWithoutCreatingAsset)
{
	InitializeTextureImportMount();
	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "UnsupportedTexture.gif";
	std::ofstream(Source, std::ios::binary | std::ios::trunc) << "not an image";
	Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), "/TextureImportTests/Unsupported");
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.Asset, nullptr);
	EXPECT_FALSE(Result.Message.empty());

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/Unsupported", AssetPath));
	EXPECT_EQ(Durin::FindPackageExact(AssetPath), nullptr);
}

TEST(FTexture2DTests, FailureStateRecordsMissingCanonicalDataOnPostLoad)
{
	InitializeTextureImportMount();
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureImportTests/FailureTestMissing", AssetPath));
	Durin::DTexture2D* Texture = nullptr;
	const auto CreateResult = Durin::CreatePackageLeafAssetForTesting(AssetPath, Texture);
	ASSERT_TRUE(CreateResult) << CreateResult.Message;
	ASSERT_NE(Texture, nullptr);
	// At creation time, the build has not run.
	EXPECT_FALSE(Texture->HasPlatformData());
	// PostLoad with no canonical imported pixels.
	Texture->PostLoad();
	EXPECT_FALSE(Texture->HasPlatformData());
	ASSERT_TRUE(Durin::UnloadPackage(Texture->GetPackage(), Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTexture2DTests, FailureState_ReadyAfterSuccessfulPostLoad)
{
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "TextureFailureMount";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	Durin::Testing::RegisterMountPointForTests(
		"/TextureFailureTests/", Root.generic_string() + "/");

	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "FailureReadySource.png";
	WriteTextureFixture(Source);
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), "/TextureFailureTests/Ready");
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_TRUE(Result.Asset->HasPlatformData());

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureFailureTests/Ready", AssetPath));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, MissingSourceAndCorruptDdcRebuildFromAuthoredPixels)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "TextureInvalidateDerivedDataCache");
	const std::filesystem::path Root =
		Durin::Testing::GetTestWorkDirectory() / "TextureInvalidateMount";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	Durin::Testing::RegisterMountPointForTests(
		"/TextureInvalidateTests/", Root.generic_string() + "/");

	const std::filesystem::path Source = Durin::Testing::GetTestWorkDirectory() / "InvalidateSource.png";
	WriteTextureFixture(Source);
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Result = Durin::AssetForge::Builtins::ImportTexture2DForTest(Source.generic_string(), "/TextureInvalidateTests/Invalid");
	ASSERT_TRUE(Result) << Result.Message;
	Durin::DTexture2D* Texture = Result.Asset;
	ASSERT_NE(Texture, nullptr);
	EXPECT_TRUE(Texture->HasPlatformData());
	ASSERT_TRUE(Texture->GetSource().IsValid());
	ASSERT_NE(Texture->GetPlatformData(), nullptr);

	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/TextureInvalidateTests/Invalid", AssetPath));
	const std::filesystem::path CopiedSource = Source;
	ASSERT_TRUE(std::filesystem::remove(CopiedSource));

	std::string Error;
	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(Texture->GetSource().IsValid());
	EXPECT_NE(Texture->GetPlatformData(), nullptr);

	const Durin::FTexturePlatformData RetainedPlatformData = *Texture->GetPlatformData();
	const auto RetainedPlatformDataIdentity = Texture->GetPlatformDataShared();
	{
		const std::array<uint8, 4> CorruptBytes = {1, 2, 3, 4};
		std::ofstream Stream(GetTextureCachePath(*Texture), std::ios::binary | std::ios::trunc);
		Stream.write(reinterpret_cast<const char*>(CorruptBytes.data()), CorruptBytes.size());
	}
	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	ASSERT_NE(Texture->GetPlatformData(), nullptr);
	ExpectPlatformDataEqual(*Texture->GetPlatformData(), RetainedPlatformData);
	// Repeated PostLoad/BeginCache calls preserve already-installed platform data.
	EXPECT_EQ(Texture->GetPlatformDataShared(), RetainedPlatformDataIdentity);
	EXPECT_TRUE(Texture->GetSource().IsValid());

	WriteTextureFixture(CopiedSource);
	Texture->PostLoad();
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(Texture->GetSource().IsValid());
	EXPECT_NE(Texture->GetPlatformData(), nullptr);

	ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}


TEST(FTexture2DTests, RasterReimportReturnsWithBuiltReplacement)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "TextureAsyncUnloadCache");
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "TextureAsyncUnload.png";
	WriteTextureFixture(Source);
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/AsyncUnload");
	ASSERT_TRUE(Imported) << Imported.Message;
	Durin::DTexture2D* Texture = Imported.Asset;
	ASSERT_NE(Texture, nullptr);
	const Durin::FTexturePlatformData LastGood = *Texture->GetPlatformData();
	const auto LastGoodPlatformDataIdentity = Texture->GetPlatformDataShared();

	WriteNpotTextureFixture(Source);
	const auto Identity = Texture->GetSource().GetIdentity();
	const auto Metadata = Texture->GetAssetImportData()->GetState();
	{
		Durin::FScopedSlowTask Parent(1, "Reimport");
		Parent.MakeDialog(true);
		const auto Snapshot = Parent.GetSnapshot();
		ASSERT_TRUE(Snapshot);
		ASSERT_TRUE(Durin::FFeedbackContext::Get().RequestCancel(Snapshot->Id));
		EXPECT_TRUE(Durin::AssetForge::Builtins::ReimportTexture2D(*Texture).Interrupted());
	}
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Metadata);
	EXPECT_EQ(Texture->GetPlatformDataShared(), LastGoodPlatformDataIdentity);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/AsyncUnload", AssetPath));
	ASSERT_TRUE(Durin::AssetForge::Builtins::ReimportTexture2D(
		*Texture));
	ASSERT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_NE(Texture->GetPlatformDataShared(), LastGoodPlatformDataIdentity);
	EXPECT_FALSE(std::ranges::equal(Texture->GetPlatformData()->Mips.front().Pixels, LastGood.Mips.front().Pixels));

	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST(FTexture2DTests, PostEditChangeUsesObjectQueriesAndManagerNotification)
{
	using namespace Durin;
	FScopedDerivedDataCacheRoot CacheRoot(Testing::GetTestWorkDirectory() / "PostEditTextureCache");
	const auto Input = Testing::GetTestWorkDirectory() / "PostEdit.png";
	WriteTextureFixture(Input);
	const auto Imported = AssetForge::Builtins::ImportTexture2DForTest(Input.generic_string(), "/TextureImportTests/PostEdit");
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Texture = Imported.Asset;
	const auto SourceIdentity = Texture->GetSource().GetIdentity();
	const auto Metadata = Texture->GetAssetImportData()->GetState();
	uint32 Notifications = 0;
	struct FNotificationScope
	{
		FDelegateHandle Handle;
		~FNotificationScope()
		{
			FAssetCompilingManager::Get().OnAssetPostCompile().Remove(Handle);
			AssetPrivate::SetTexture2DCompilationPhaseHookForTests({});
			FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} Scope{FAssetCompilingManager::Get().OnAssetPostCompile().AddLambda(
		[&](const FAssetPostCompileData& Data) {
			if (Data.CompilerName != FName("Durin.Texture")) return;
			for (const auto& Asset : Data.Assets)
			{
				if (Asset.Get() != Texture) continue;
				++Notifications;
				EXPECT_TRUE(Texture->IsAsyncCacheComplete());
				EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).Phase, ETexture2DCompilationPhase::Ready);
				EXPECT_TRUE(Texture->HasPlatformData());
			}
		})};
	Texture->PostEditChange();
	EXPECT_FALSE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Notifications, 0u);
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_EQ(Notifications, 1u);
	const auto RequestId = AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId;
	const auto* UsageProperty = Texture->GetClass()->FindPropertyByName("Usage");
	ASSERT_NE(UsageProperty, nullptr);
	Texture->PostEditChangeProperty({.MemberProperty = UsageProperty, .ChangeType = EPropertyChangeType::Interactive});
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId, RequestId);
	Texture->PostEditChangeProperty({.MemberProperty = UsageProperty});
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	EXPECT_NE(AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId, RequestId);
	EXPECT_EQ(Notifications, 2u);
	Texture->PostEditChange();
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Texture);
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Durin::AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).Phase, ETexture2DCompilationPhase::Canceled);
	EXPECT_EQ(Notifications, 2u);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), SourceIdentity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Metadata);
	EXPECT_TRUE(UnloadPackage(Texture->GetPackage()));
}

TEST(FTexture2DTests, ReimportSaveFailureIsSeparateAndRetainsCommittedData)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "ReimportSaveFailure");
	const auto Input = Durin::Testing::GetTestWorkDirectory() / "Input.png";
	WriteTextureFixture(Input);
	const std::string AssetPath = "/TextureImportTests/SaveFailure";
	const auto Imported = Durin::AssetForge::Builtins::ImportTexture2DForTest(Input.generic_string(), AssetPath);
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Texture = Imported.Asset;
	const auto Resolved = Durin::FMountPaths::ResolveAssetPath(AssetPath, Durin::EMountPathExistence::AllowMissing);
	ASSERT_TRUE(Resolved);
	auto Destination = Resolved->PhysicalPath;
	Destination += ".dasset";
	ASSERT_TRUE(std::filesystem::remove(Destination));
	ASSERT_TRUE(std::filesystem::create_directory(Destination));
	WriteNpotTextureFixture(Input);
	const auto Prepared = Durin::AssetForge::Builtins::PrepareTexture2DImport(Input.generic_string());
	ASSERT_TRUE(Prepared);
	std::optional<Durin::FReimportResult> Completed;
	Durin::FReimportManager::Reimport(*Texture, {},
		[&](Durin::FReimportResult Result) { Completed = std::move(Result); });
	ASSERT_TRUE(Completed);
	EXPECT_EQ(Completed->Status, Durin::EReimportResult::Succeeded);
	ASSERT_TRUE(Completed->SaveResult);
	EXPECT_FALSE(*Completed->SaveResult);
	EXPECT_TRUE(*Completed);
	EXPECT_EQ(Completed->FactoryCause, nullptr);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Prepared->Source.GetIdentity());
	EXPECT_EQ(Texture->GetAssetImportData()->GetSourceData().FindByRole("source")->GetContentHash(), Prepared->ContentHash);
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	ASSERT_TRUE(std::filesystem::remove(Destination));
	ASSERT_TRUE(std::filesystem::remove(Input));
	// Persistence retry uses the committed data, without repeating import.
	ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
	EXPECT_TRUE(Durin::UnloadPackage(Texture->GetPackage()));
}

TEST(FTexture2DTests, ImportedCommitRejectsInvalidMetadataAndRetiresPriorCompilation)
{
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "ImportedSourceCommit");
	const auto Original = Durin::Testing::GetTestWorkDirectory() / "Original.png";
	const auto Replacement = Durin::Testing::GetTestWorkDirectory() / "Replacement.png";
	WriteTextureFixture(Original);
	WriteNpotTextureFixture(Replacement);
	const auto Imported = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Original.generic_string(), "/TextureImportTests/AuthoredCommit");
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Texture = Imported.Asset;
	const auto OldIdentity = Texture->GetSource().GetIdentity();
	const auto OldMetadata = Texture->GetAssetImportData()->GetState();
	const auto OldProduct = Texture->GetPlatformDataShared();
	const auto Prepared = Durin::AssetForge::Builtins::PrepareTexture2DImport(Replacement.generic_string());
	ASSERT_TRUE(Prepared);
	auto InvalidMetadata = OldMetadata;
	InvalidMetadata.SourceData.Sources.front().Hint = "Invalid/./Outside.png";
	EXPECT_FALSE(Texture->SetImportedSource(Prepared->Source, {}, std::move(InvalidMetadata)));
	EXPECT_EQ(Texture->GetSource().GetIdentity(), OldIdentity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), OldMetadata);
	EXPECT_EQ(Texture->GetPlatformDataShared(), OldProduct);
	auto Retired = std::make_shared<uint32>(0);
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = Texture->CreateBuildRequest({}).value()}, [Texture, OldIdentity, OldMetadata, Retired](Durin::FTextureOperationResult Result) {
			EXPECT_EQ(Result.Status, Durin::ETextureCompilationStatus::Succeeded);
			EXPECT_EQ(Texture->GetSource().GetIdentity(), OldIdentity);
			EXPECT_EQ(Texture->GetAssetImportData()->GetState(), OldMetadata);
			++*Retired;
		}));
	auto Metadata = OldMetadata;
	Metadata.SourceData.Sources.front().Hint = Replacement.generic_string();
	Metadata.SourceData.Sources.front().HintBase = Durin::ESourceHintBase::Absolute;
	Metadata.SourceData.Sources.front().ContentHashLow = Prepared->ContentHash.HashLow;
	Metadata.SourceData.Sources.front().ContentHashHigh = Prepared->ContentHash.HashHigh;
	Metadata.SourceData.Sources.front().ByteCount = Prepared->ByteCount;
	const Durin::FTexture2DBuildSettings Settings{.Usage = Durin::ETextureUsage::DataMask, .bSRGB = false};
	ASSERT_TRUE(Texture->SetImportedSource(Prepared->Source, Settings, Metadata));
	EXPECT_EQ(*Retired, 1u);
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Prepared->Source.GetIdentity());
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Metadata);
	EXPECT_EQ(Texture->GetUsage(), Settings.Usage);
	EXPECT_FALSE(Texture->IsSRGB());
	EXPECT_FALSE(Texture->HasPlatformData());
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	EXPECT_TRUE(Durin::UnloadPackage(Texture->GetPackage(), Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTexture2DTests, ReimportManagerSavesOnlyWhenRequested)
{
	InitializeTextureImportMount();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "TextureImportRollbackDdc");
	const std::filesystem::path Source =
		Durin::Testing::GetTestWorkDirectory() / "TextureImportRollback.png";
	WriteTextureFixture(Source);
	const Durin::Testing::TFactoryImportResult<Durin::DTexture2D> Imported = Durin::AssetForge::Builtins::ImportTexture2DForTest(
		Source.generic_string(), "/TextureImportTests/ImportRollback");
	ASSERT_TRUE(Imported) << Imported.Message;
	Durin::DTexture2D* Texture = Imported.Asset;
	ASSERT_NE(Texture, nullptr);
	ASSERT_NE(Texture->GetAssetImportData(), nullptr);
	const Durin::FSourceFile* ImportedSource =
		Texture->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	const Durin::FReimportCapabilities Capabilities =
		Durin::FReimportManager::GetCapabilities(*Texture);
	EXPECT_TRUE(Capabilities.bCanReimport) << Capabilities.Diagnostic;
	EXPECT_TRUE(Capabilities.bCanReimportFromFile) << Capabilities.Diagnostic;
	const std::string PriorSource = ImportedSource->Hint;
	const Durin::FTexturePlatformData PriorPlatform = *Texture->GetPlatformData();
	const std::string PriorKey = GetTextureDerivedDataKey(*Texture);
	const auto PriorPlatformDataIdentity = Texture->GetPlatformDataShared();
	ASSERT_FALSE(Texture->GetPackage()->IsDirty());

	WriteNpotTextureFixture(Source);
	Durin::FPackagePath AssetPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/TextureImportTests/ImportRollback", AssetPath));
	Durin::FReimportResult Reimported;
	Durin::FReimportManager::Reimport(*Texture, {},
		[&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	ASSERT_TRUE(Texture->FinishCachePlatformData(10.0));
	ASSERT_TRUE(Reimported) << Reimported.Message;
	ASSERT_NE(Texture->GetAssetImportData(), nullptr);
	ImportedSource = Texture->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	EXPECT_EQ(ImportedSource->Hint, PriorSource);
	EXPECT_FALSE(std::ranges::equal(Texture->GetPlatformData()->Mips.front().Pixels, PriorPlatform.Mips.front().Pixels));
	EXPECT_NE(GetTextureDerivedDataKey(*Texture), PriorKey);
	EXPECT_NE(Texture->GetPlatformDataShared(), PriorPlatformDataIdentity);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());

	const Durin::FTexturePlatformData LastGood = *Texture->GetPlatformData();
	const auto LastGoodPlatformDataIdentity = Texture->GetPlatformDataShared();
	const std::filesystem::path Corrupt =
		Durin::Testing::GetTestWorkDirectory() / "TextureManagerCorrupt.png";
	const std::array CorruptBytes{std::byte{0x01}, std::byte{0x02}};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(CorruptBytes, Corrupt));
	const std::array Files{Corrupt.generic_string()};
	Durin::FReimportManager::ReimportFromFiles(*Texture, Files, {.bSave = false},
		[&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	EXPECT_EQ(Reimported.Status, Durin::EReimportResult::Failed);
	const auto* Detail = dynamic_cast<const Durin::AssetForge::Builtins::FTexture2DFactoryError*>(Reimported.FactoryCause.get());
	ASSERT_NE(Detail, nullptr);
	EXPECT_FALSE(Detail->Diagnostic.empty());
	EXPECT_EQ(Texture->GetPlatformDataShared(), LastGoodPlatformDataIdentity);
	ExpectPlatformDataEqual(*Texture->GetPlatformData(), LastGood);
	Durin::FReimportManager::Reimport(*Texture, {.bSave = false},
		[&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	ASSERT_TRUE(Reimported) << Reimported.Message;
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	ASSERT_TRUE(Durin::SavePackage(Texture->GetPackage()));
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackageForTests(AssetPath));
}

namespace
{
	class FUpdateTestTexture final : public Durin::FRHITexture {};

	struct FUpdateResourceObservations
	{
		int Initialized = 0;
		int Released = 0;
		int Destroyed = 0;
	};

	class FUpdateTestResource final : public Durin::FTextureResource
	{
	public:
		FUpdateTestResource(Durin::FTextureReference& Reference, FUpdateResourceObservations& InEvents)
			: FTextureResource(&Reference), Events(InEvents) {}
		~FUpdateTestResource() override { ++Events.Destroyed; }
		auto InitRHI(Durin::FRHICommandListBase&) -> void override
		{
			++Events.Initialized;
			SetTextureRHI_RenderThread(new FUpdateTestTexture());
		}
		auto ReleaseRHI() -> void override
		{
			++Events.Released;
			FTextureResource::ReleaseRHI();
		}
	private:
		FUpdateResourceObservations& Events;
	};

	class FTextureResourceLifetimeTests : public testing::Test
	{
	protected:
		std::optional<Durin::Testing::FScopedRenderingThread> RenderQueue;
		auto SetUp() -> void override
		{
			RenderQueue.emplace();
		}
		auto TearDown() -> void override
		{
			if (!RenderQueue) return;
			Durin::FlushRenderingCommands();
			Durin::FRHITextureReference::DefaultTexture = nullptr;
			Durin::EnqueueRenderCommand("DrainOwnedTextureTestResources", [](Durin::FRHICommandListImmediate&) {
				for (;;)
				{
					std::vector<Durin::FRHIResource*> Resources;
					Durin::FRHIResource::GatherResourcesToDelete(Resources);
					if (Resources.empty()) break;
					Durin::FRHIResource::DeleteResources(Resources);
				}
			});
			Durin::FlushRenderingCommands();
			RenderQueue.reset();
		}
		auto Start(Durin::FTextureResource& Resource,
			Durin::FTextureReference& Reference, bool bInitialize = false) -> void
		{
			Durin::EnqueueRenderCommand("OwnedTextureTestInit", [&Resource, &Reference, bInitialize](Durin::FRHICommandListImmediate& Commands) {
				if (bInitialize) Reference.InitResource(Commands);
				Reference.ResetToFallback_RenderThread();
				Resource.InitResource(Commands);
				if (Resource.GetTextureRHI_RenderThread()) Resource.PublishTexture_RenderThread();
			});
			Durin::FRenderCommandFence Fence;
			Fence.BeginFence();
			Fence.Wait();
		}
		auto Retire(std::unique_ptr<Durin::FTextureResource> Resource) -> void
		{
			Resource->BeginRelease_GameThread();
			Durin::BeginCleanupRenderResource(Durin::FDeferredRenderResourceCleanup(std::move(Resource)));
			Durin::FlushRenderingCommands();
		}

		auto Resolve(Durin::FTextureReference& Reference) -> Durin::FRHITexture*
		{
			Durin::FRHITexture* Result = nullptr;
			Durin::EnqueueRenderCommand("ResolveOwnedTextureTest", [&Reference, &Result](Durin::FRHICommandListImmediate&) {
				EXPECT_TRUE(Reference.IsInitialized());
				Result = Reference.GetReferencedTexture_RenderThread();
			});
			Durin::FlushRenderingCommands();
			return Result;
		}
	};
}

namespace Durin
{
	struct FTextureLifetimeTestAccess
	{
		static void InitWithoutDevice(DTexture& Texture)
		{
			Texture.InitTextureReference();
		}

		static void ReleaseBeforeGC(DTexture& Texture)
		{
			Texture.BeginFinalReleaseResource();
		}
	};
}

TEST_F(FTextureResourceLifetimeTests, EarlyShutdownAndGarbageCollectionShareOneReleaseFence)
{
	using namespace Durin;
	FRHITextureReference::DefaultTexture = new FUpdateTestTexture();
	auto* Texture = NewObject<DTexture2D>();
	const FObjectKey Key(Texture);
	std::latch Entered(1), Resume(1), AfterRelease(1), Finish(1);
	EnqueueRenderCommand("HoldReferenceInit", [&](FRHICommandListImmediate&) {
		Entered.count_down();
		Resume.wait();
	});
	Entered.wait();
	FTextureLifetimeTestAccess::InitWithoutDevice(*Texture);
	auto Consumer = Texture->GetTextureReferenceRHI();
	EXPECT_TRUE(Consumer);
	FTextureLifetimeTestAccess::ReleaseBeforeGC(*Texture);
	EXPECT_FALSE(Texture->GetTextureReferenceRHI());
	EnqueueRenderCommand("HoldAfterEarlyRelease", [&](FRHICommandListImmediate&) {
		AfterRelease.count_down();
		Finish.wait();
	});

	MarkAsGarbage(Texture);
	CollectGarbage(EObjectFlags::Standalone, false);
	FinalizeIncrementalReachabilityAnalysis();
	UnhashUnreachableObjects(false);
	EXPECT_EQ(GDObjectArray.Resolve(Key), Texture);
	EXPECT_FALSE(Texture->IsReadyForFinishDestroy());
	Resume.count_down();
	AfterRelease.wait();
	// No second release or replacement fence may be queued behind the second gate.
	EXPECT_TRUE(Texture->IsReadyForFinishDestroy());
	Finish.count_down();
	EnqueueRenderCommand("CheckRetiredConsumer", [Consumer](FRHICommandListImmediate&) {
		ASSERT_TRUE(Consumer);
		EXPECT_TRUE(Consumer->IsDefaultTexture());
	});
	FlushRenderingCommands();
	IncrementalPurgeGarbage(false);
	EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
}

TEST_F(FTextureResourceLifetimeTests, LateReleasePreservesNewTarget)
{
	Durin::FTextureRHIRef Fallback(new FUpdateTestTexture());
	Durin::FRHITextureReference::DefaultTexture = Fallback;
	Durin::FTextureReference Reference;
	FUpdateResourceObservations OldEvents, NewEvents;
	auto Old = std::make_unique<FUpdateTestResource>(Reference, OldEvents);
	Start(*Old, Reference, true);
	auto OldSnapshot = Old->GetTextureRHI_GameThread();
	EXPECT_NE(OldSnapshot, nullptr);
	auto New = std::make_unique<FUpdateTestResource>(Reference, NewEvents);
	Start(*New, Reference);
	auto NewSnapshot = New->GetTextureRHI_GameThread();
	EXPECT_NE(NewSnapshot, OldSnapshot);
	Retire(std::move(Old));
	EXPECT_EQ(Resolve(Reference), NewSnapshot.GetReference());
	EXPECT_EQ(OldEvents.Released, 1);
	EXPECT_EQ(OldEvents.Destroyed, 1);
	Retire(std::move(New));
	EXPECT_EQ(Resolve(Reference), Fallback.GetReference());
	EXPECT_EQ(NewEvents.Destroyed, 1);
	Reference.BeginRelease_GameThread();
	Durin::FlushRenderingCommands();
}

TEST_F(FTextureResourceLifetimeTests, QueuedReleaseRetainsResourceUntilInitializationAndRetirementComplete)
{
	Durin::FTextureRHIRef Fallback(new FUpdateTestTexture());
	Durin::FRHITextureReference::DefaultTexture = Fallback;
	Durin::FTextureReference Reference;
	FUpdateResourceObservations Events;
	auto Resource = std::make_unique<FUpdateTestResource>(Reference, Events);
	std::latch Entered(1), Resume(1);
	Durin::EnqueueRenderCommand("HoldTextureLifetime", [&](Durin::FRHICommandListImmediate&) {
		Entered.count_down(); Resume.wait();
	});
	Entered.wait();
	Durin::EnqueueRenderCommand("InitBeforeTextureRetirement", [Pointer = Resource.get(), &Reference](Durin::FRHICommandListImmediate& Commands) {
		Reference.InitResource(Commands);
		Pointer->InitResource(Commands);
		Pointer->PublishTexture_RenderThread();
	});
	Resource->BeginRelease_GameThread();
	Durin::BeginCleanupRenderResource(Durin::FDeferredRenderResourceCleanup(std::move(Resource)));
	Durin::FRenderCommandFence Fence;
	Fence.BeginFence();
	EXPECT_FALSE(Fence.IsFenceComplete());
	EXPECT_EQ(Events.Destroyed, 0);
	Resume.count_down();
	Fence.Wait();
	EXPECT_EQ(Events.Initialized, 1);
	EXPECT_EQ(Events.Released, 1);
	EXPECT_EQ(Events.Destroyed, 1);
	EXPECT_EQ(Resolve(Reference), Fallback.GetReference());
	Reference.BeginRelease_GameThread();
	Durin::FlushRenderingCommands();
}

TEST(FTextureResourceAdmissionTests, MissingPlatformDataDoesNotAdmitWork)
{

	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	Texture->UpdateResource();
	EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
	EXPECT_EQ(Texture->GetResource(), nullptr);
}

TEST(FTextureResourceAdmissionTests, MissingRHIRejectsSynchronouslyWithoutTaskExecutor)
{
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	Texture->SetPlatformData(std::make_unique<Durin::FTexturePlatformData>(MakeSingleMipPlatformData()));
	for (int Attempt = 0; Attempt < 3; ++Attempt)
	{
		Texture->UpdateResource();
		EXPECT_FALSE(Texture->HasPendingRenderResourceInitialization());
		EXPECT_EQ(Texture->GetResource(), nullptr);
	}
}

TEST(FTexture2DTests, DDSReimportPublishesOnlyBuiltReplacements)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	FScopedDerivedDataCacheRoot CacheRoot(Testing::GetTestWorkDirectory() / "DDSReplacementCache");
	const auto File = Testing::GetTestWorkDirectory() / "Channels.DDS";
	const std::array<uint16, 5> Levels{0, 1, 65535, 32768, 43210};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 56, 2, 2, 2, std::as_bytes(std::span(Levels))));
	auto Prepared = PrepareTexture2DImport(File.generic_string());
	ASSERT_TRUE(Prepared) << Prepared.error();
	const auto Usage = Prepared->InferUsage();
	EXPECT_EQ(Usage, ETextureUsage::DataMask);
	const auto Imported = ImportTexture2DForTest(File.generic_string(), "/TextureImportTests/DDSChannels", {.Usage = Usage});
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Texture = Imported.Asset;
	ASSERT_TRUE(Texture->HasPlatformData());
	const auto& Product = *Texture->GetPlatformData();
	ASSERT_EQ(Product.PixelFormat, EPixelFormat::R16_UNORM);
	ASSERT_EQ(Product.Mips.size(), 2u);
	EXPECT_TRUE(std::ranges::equal(Product.Mips.front().Pixels.GetBytes(), std::as_bytes(std::span(Levels).first(4))));
	EXPECT_TRUE(std::ranges::equal(Product.Mips.back().Pixels.GetBytes(), std::as_bytes(std::span(Levels).last(1))));
	const auto Previous = Texture->GetAssetImportData()->GetState();
	const auto Identity = Texture->GetSource().GetIdentity();
	EXPECT_EQ(Identity, Prepared->Source.GetIdentity());
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 56, 2, 2, 2, {}, 2));
	EXPECT_FALSE(ReimportTexture2D(*Texture));
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Previous);
	EXPECT_EQ(Texture->GetPlatformData(), &Product);
	const std::array<uint16, 4> Replacement{0, 0, 65535, 65535};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 56, 2, 2, 1, std::as_bytes(std::span(Replacement))));
	{
		FScopedSlowTask Parent(1, "Reimport");
		Parent.MakeDialog(true);
		const auto Snapshot = Parent.GetSnapshot();
		ASSERT_TRUE(Snapshot);
		ASSERT_TRUE(FFeedbackContext::Get().RequestCancel(Snapshot->Id));
		EXPECT_TRUE(ReimportTexture2D(*Texture).Interrupted());
	}
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Previous);
	EXPECT_EQ(Texture->GetPlatformData(), &Product);
	ASSERT_TRUE(ReimportTexture2D(*Texture));
	EXPECT_NE(Texture->GetSource().GetIdentity(), Identity);
	EXPECT_NE(Texture->GetAssetImportData()->GetState(), Previous);
	ASSERT_TRUE(Texture->HasPlatformData());
	const auto& Last = Texture->GetPlatformData()->Mips.back();
	const std::array<uint16, 1> Mean{32768};
	EXPECT_TRUE(std::ranges::equal(Last.Pixels.GetBytes(), std::as_bytes(std::span(Mean))));
	ASSERT_TRUE(std::filesystem::remove(File));
	const auto NewIdentity = Texture->GetSource().GetIdentity();
	Texture->PostEditChange();
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Texture);
	EXPECT_EQ(AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).Phase, ETexture2DCompilationPhase::Canceled);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), NewIdentity);
	EXPECT_TRUE(UnloadPackage(Texture->GetPackage(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTexture2DTests, CanceledDDSTaskDiscardsPreparedSnapshotBeforePublication)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	const auto File = Testing::GetTestWorkDirectory() / "Canceled.dds";
	const std::array<uint8, 2> Channels{64, 192};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 49, 1, 1, 1, std::as_bytes(std::span(Channels))));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/CanceledDDS", Path));
	DTexture2D* Existing = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Existing));
	auto* Factory = NewObject<DTexture2DFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	FFeedbackContext Feedback;
	FScopedSlowTask Scope(1, "Import", Feedback);
	Scope.MakeDialog(true);
	const auto Snapshot = Scope.GetSnapshot();
	ASSERT_TRUE(Snapshot);
	ASSERT_TRUE(Feedback.RequestCancel(Snapshot->Id));
	const FAssetImportInputs Inputs{.Filename = File.generic_string()};
	auto CheckCanceled = [&] {
		bool Canceled = false;
		EXPECT_EQ(Factory->FactoryCreateFile(DTexture2D::StaticClass(), Existing->GetPackage(), FName("Candidate"),
			EObjectFlags::NoFlags, Inputs, nullptr, &Feedback, Canceled), nullptr);
		EXPECT_TRUE(Canceled);
	};
	CheckCanceled();
	auto Input = PrepareTexture2DImport(File.generic_string());
	ASSERT_TRUE(Input);
	Factory->SetPreparedImport(std::make_shared<FPreparedTexture2DImport>(std::move(*Input)));
	ASSERT_TRUE(std::filesystem::remove(File));
	CheckCanceled();
	EXPECT_TRUE(UnloadPackage(Existing->GetPackage(), EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTexture2DTests, DDSIncompatibleReplacementRetainsSourceProvenanceAndPlatformData)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	const auto File = Testing::GetTestWorkDirectory() / "DDSColor.dds";
	const std::array<uint8, 4> Color{12, 34, 56, 255};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 1, 1, 1, std::as_bytes(std::span(Color))));
	auto Imported = ImportTexture2DForTest(File.generic_string(), "/TextureImportTests/DDSColor");
	ASSERT_TRUE(Imported) << Imported.Message;
	auto* Texture = Imported.Asset;
	ASSERT_EQ(Texture->GetUsage(), ETextureUsage::Color);
	EXPECT_FALSE(Texture->IsSRGB());
	const auto Source = Texture->GetSource().GetIdentity();
	const auto Metadata = Texture->GetAssetImportData()->GetState();
	const auto Installed = Texture->GetPlatformDataShared();
	ASSERT_TRUE(Installed);
	const auto Before = AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture);
	const auto Settings = Texture->GetBuildSettings();
	// File selection and stored hints must reject the same incompatible recipe before submission.
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 61, 2, 2, 1, std::as_bytes(std::span(Color))));
	auto Candidate = PrepareTexture2DImport(File.generic_string());
	ASSERT_TRUE(Candidate);
	EXPECT_EQ(Candidate->InferUsage(), ETextureUsage::DataMask);
	const auto Initial = Texture->SetImportedSource(Candidate->Source, Settings, Metadata);
	ASSERT_FALSE(Initial);
	const auto Reimported = ReimportTexture2D(*Texture);
	ASSERT_EQ(Reimported.Status, EReimportResult::Failed);
	EXPECT_EQ(Reimported.Message, Initial.error());
	EXPECT_NE(Reimported.Message.find("Color"), std::string::npos);
	const auto Selected = ReimportTexture2DFromFile(*Texture, File.generic_string());
	ASSERT_EQ(Selected.Status, EReimportResult::Failed);
	EXPECT_EQ(Selected.Message, Initial.error());
	ASSERT_TRUE(Selected.FactoryCause);
	EXPECT_EQ(Selected.FactoryCause->Format(), Selected.Message);

	const auto Unsupported = File.parent_path() / "Disguised.texture";
	ASSERT_TRUE(std::filesystem::copy_file(File, Unsupported, std::filesystem::copy_options::overwrite_existing));
	const auto Preparation = PrepareTexture2DImport(Unsupported.generic_string());
	ASSERT_FALSE(Preparation);
	const auto Rejected = ReimportTexture2DFromFile(*Texture, Unsupported.generic_string());
	EXPECT_EQ(Rejected.Status, EReimportResult::Failed);
	EXPECT_EQ(Rejected.Message, Preparation.error());
	EXPECT_EQ(AssetPrivate::GetTexture2DCompilationDiagnosticForTests(*Texture).RequestId, Before.RequestId);
	EXPECT_EQ(Texture->GetBuildSettings(), Settings);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), Source);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Metadata);
	EXPECT_EQ(Texture->GetPlatformDataShared(), Installed);
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	EXPECT_TRUE(UnloadPackage(Texture->GetPackage()));
}

TEST(FTextureDDSTests, RejectsInvalidSlicedInputsBeforeObjectCreation)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/DDSInvalid", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(Package);
	const auto File = Testing::GetTestWorkDirectory() / "InvalidSliced.dds";
	auto* Cube = NewObject<DTextureCubeFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	auto* Volume = NewObject<DVolumeTextureFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	const FAssetImportInputs Inputs{.Filename = File.generic_string()};
	auto Reject = [&](DFactory* Factory) {
		const auto Before = GDObjectArray.GetObjectsWithOuter(Package, EObjectQueryScope::LiveOnly);
		bool Canceled = false;
		EXPECT_EQ(Factory->FactoryCreateFile(Factory->GetSupportedClass(), Package, FName("Candidate"),
			EObjectFlags::NoFlags, Inputs, nullptr, nullptr, Canceled), nullptr);
		EXPECT_FALSE(Canceled);
		EXPECT_EQ(GDObjectArray.GetObjectsWithOuter(Package, EObjectQueryScope::LiveOnly), Before);
	};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 2, 1, 1, FByteBuffer(48), 1, 0, true));
	Reject(Cube);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 1, 1, 1, FByteBuffer(48), 2, 0, true));
	Reject(Cube);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 61, 1, 1, 1, FByteBuffer(6), 1, 0, true));
	Reject(Cube);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 1, 1, 1, FByteBuffer(24), 1, 0, true));
	Reject(Volume);
	auto Bytes = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Bytes);
	(*Bytes)[113] = std::byte{0x06}; // Cube flag with only +X.
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, File));
	Reject(Cube);
	const auto Selection = DFactory::FindFactoryForFile(File.generic_string());
	ASSERT_FALSE(Selection);
	EXPECT_NE(Selection.error().find("face flags"), std::string::npos) << Selection.error();
	(*Bytes)[113] = std::byte{0xfe};
	(*Bytes)[136] = std::byte{0}; // DX10 and legacy flags disagree.
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, File));
	Reject(Cube);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 56, 1, 1, 1, FByteBuffer(4), 1, 2));
	Reject(Volume);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 29, 1, 1, 1, FByteBuffer(8), 1, 2));
	Reject(Volume);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 61, 2, 2, 2, FByteBuffer(12), 1, 3));
	Reject(Volume); // Missing terminal 1x1x1.
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FTextureDDSTests, HeaderSelectionPreservesEveryVolumeFormatAndRejectsDamagedReplacement)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	const auto File = Testing::GetTestWorkDirectory() / "VolumeFormats.DDS";
	struct FCase { uint32 DXGI, Size; EPixelFormat Format; };
	const FCase Cases[] = {{61, 1, EPixelFormat::R8_UNORM}, {49, 2, EPixelFormat::RG8_UNORM},
		{28, 4, EPixelFormat::RGBA8_UNORM}, {54, 2, EPixelFormat::R16_FLOAT}, {10, 8, EPixelFormat::RGBA16_FLOAT}};
	for (const auto& Entry : Cases)
	{
		SCOPED_TRACE(Entry.DXGI);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/TextureImportTests/DDSVolume{}", Entry.DXGI), Path));
		FByteBuffer Bytes(Entry.Size * 13);
		std::ranges::fill(std::span(Bytes).last(Entry.Size), std::byte{0x34});
		ASSERT_TRUE(Testing::WriteTextureDDS(File, Entry.DXGI, 2, 2, 2, Bytes, 1, 3));
		auto* Volume = Cast<DVolumeTexture>(Testing::ImportFactoryAssetForTest(Path, nullptr, File.generic_string()));
		ASSERT_TRUE(Volume);
		const auto Installed = Volume->GetPlatformDataShared();
		ASSERT_TRUE(Installed);
		EXPECT_EQ(Installed->PixelFormat, Entry.Format);
		ASSERT_EQ(Installed->Mips.size(), 2u);
		EXPECT_TRUE(std::ranges::equal(Installed->Mips.back().Voxels.GetBytes(), std::span(Bytes).last(Entry.Size)));
		const auto Id = Volume->GetSource().GetIdentity();
		const auto Metadata = Volume->GetAssetImportData()->GetState();
		Volume->GetPackage()->ClearDirty();
		Bytes.pop_back();
		ASSERT_TRUE(Testing::WriteTextureDDS(File, Entry.DXGI, 2, 2, 2, Bytes, 1, 3));
		auto* Factory = NewObject<DVolumeTextureFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
		FReimportResult Result;
		Factory->Reimport(*Volume, [&](auto Completed) { Result = std::move(Completed); });
		EXPECT_EQ(Result.Status, EReimportResult::Failed);
		EXPECT_FALSE(Result.Message.empty());
		EXPECT_EQ(Volume->GetSource().GetIdentity(), Id);
		EXPECT_EQ(Volume->GetPlatformDataShared(), Installed);
		EXPECT_EQ(Volume->GetAssetImportData()->GetState(), Metadata);
		EXPECT_FALSE(Volume->GetPackage()->IsDirty());

		Bytes.push_back(std::byte{0x35});
		ASSERT_TRUE(Testing::WriteTextureDDS(File, Entry.DXGI, 2, 2, 2, Bytes, 1, 3));
		const std::array Files{File.generic_string()};
		int Notifications = 0;
		const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Changed) {
			if (!Changed || *Changed != Path) return;
			++Notifications;
			EXPECT_NE(Volume->GetSource().GetIdentity(), Id);
			EXPECT_NE(Volume->GetAssetImportData()->GetState(), Metadata);
			EXPECT_EQ(Volume->GetPlatformDataShared()->PixelFormat, Entry.Format);
		});
		Factory->ReimportFromFiles(*Volume, Files, [&](auto Completed) { Result = std::move(Completed); });
		OnAssetPackagesChanged().Remove(Handle);
		ASSERT_TRUE(Result) << Result.Message;
		EXPECT_EQ(Notifications, 1);
		EXPECT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	}
}

TEST(FTextureDDSTests, HeaderSelectionKeeps2DAndDistinguishesCubeTailAlpha)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeTextureImportMount();
	const auto File = Testing::GetTestWorkDirectory() / "Faces.dds";
	FPackagePath Flat, CubePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/DDSFlat", Flat));
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/DDSFaces", CubePath));
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 1, 1, 1, FByteBuffer(4, std::byte{255})));
	auto* Image = Cast<DTexture2D>(Testing::ImportFactoryAssetForTest(Flat, nullptr, File.generic_string()));
	ASSERT_TRUE(Image && Image->FinishCachePlatformData());
	ASSERT_TRUE(UnloadPackage(Flat, EAssetPackageUnloadPolicy::DiscardUnsaved));
	FByteBuffer Bytes(6 * 5 * 4, std::byte{255});
	Bytes.back() = std::byte{0};
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 29, 2, 2, 2, Bytes, 1, 0, true));
	auto* Cube = Cast<DTextureCube>(Testing::ImportFactoryAssetForTest(CubePath, nullptr, File.generic_string()));
	ASSERT_TRUE(Cube && Cube->HasPlatformData());
	ASSERT_TRUE(Cube->IsSRGB());
	EXPECT_EQ(Cube->GetSource().GetTransparencyMask(), 32u);
	EXPECT_EQ(Cube->GetPixelFormat(), EPixelFormat::BC3_UNORM_SRGB);
	ASSERT_TRUE(ReadTextureCubeFaces(Cube->GetSource()).IsValid());
	auto* Factory = NewObject<DTextureCubeFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	const FAssetImportInputs Inputs{.Filename = "PositiveX.png"};
	Factory->ConfigureFaces({});
	std::string Error;
	FFeedbackContext Feedback({}, [&](ELogLevel, std::string_view Message) { Error += Message; });
	bool Canceled = false;
	EXPECT_FALSE(Factory->FactoryCreateFile(DTextureCube::StaticClass(), Cube->GetPackage(), FName("Candidate"),
		EObjectFlags::NoFlags, Inputs, Cube, &Feedback, Canceled));
	EXPECT_NE(Error.find("same source layout"), std::string::npos);

	FReimportResult Result;
	int Completions = 0;
	auto Complete = [&](FReimportResult Done) { ++Completions; Result = std::move(Done); };
	const std::array Files{File.generic_string()};
	auto Metadata = Cube->GetAssetImportData()->GetState();
	Metadata.SourceData.Sources.front().Hint.clear();
	Cube->GetAssetImportData()->SetState(Metadata);
	const auto Caps = Factory->GetReimportCapabilities(*Cube);
	EXPECT_FALSE(Caps.bCanReimport);
	EXPECT_TRUE(Caps.bCanReimportFromFile);
	const auto Platform = Cube->GetPlatformDataShared();
	Cube->GetPackage()->ClearDirty();
	Factory->ReimportFromFiles(*Cube, {}, Complete);
	EXPECT_EQ(Completions, 1);
	EXPECT_EQ(Result.Status, EReimportResult::Failed);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 1, 1, 1, FByteBuffer(4, std::byte{255})));
	Factory->ReimportFromFiles(*Cube, Files, Complete);
	EXPECT_EQ(Completions, 2);
	EXPECT_EQ(Result.Status, EReimportResult::Failed);
	EXPECT_EQ(Cube->GetPlatformDataShared(), Platform);
	EXPECT_EQ(Cube->GetAssetImportData()->GetState(), Metadata);
	EXPECT_FALSE(Cube->GetPackage()->IsDirty());

	ASSERT_TRUE(Testing::WriteTextureDDS(File, 28, 2, 2, 1, FByteBuffer(96, std::byte{255}), 1, 0, true));
	{
		FScopedSlowTask Parent(1, "Reimport");
		Parent.MakeDialog(true);
		const auto Snapshot = Parent.GetSnapshot();
		ASSERT_TRUE(Snapshot);
		ASSERT_TRUE(FFeedbackContext::Get().RequestCancel(Snapshot->Id));
		Factory->ReimportFromFiles(*Cube, Files, Complete);
		EXPECT_EQ(Completions, 3);
		EXPECT_TRUE(Result.Interrupted());
	}
	EXPECT_EQ(Cube->GetPlatformDataShared(), Platform);
	EXPECT_EQ(Cube->GetAssetImportData()->GetState(), Metadata);
	EXPECT_FALSE(Cube->GetPackage()->IsDirty());

	int Notifications = 0;
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Changed) {
		if (!Changed || *Changed != CubePath) return;
		++Notifications;
		EXPECT_TRUE(Factory->GetReimportCapabilities(*Cube).bCanReimport);
		EXPECT_EQ(Cube->GetSource().GetLayers().front().NumMips, 1u);
		EXPECT_EQ(Cube->GetPixelFormat(), EPixelFormat::BC1_UNORM_SRGB);
	});
	Factory->ReimportFromFiles(*Cube, Files, Complete);
	OnAssetPackagesChanged().Remove(Handle);
	EXPECT_EQ(Notifications, 1);
	EXPECT_EQ(Completions, 4);
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_TRUE(Cube->IsSRGB());
	EXPECT_EQ(Cube->GetSource().GetLayers().front().NumMips, 1u);
	EXPECT_EQ(Cube->GetNumMips(), 2u);
	EXPECT_EQ(Cube->GetPixelFormat(), EPixelFormat::BC1_UNORM_SRGB);
	ASSERT_TRUE(Factory->GetReimportCapabilities(*Cube).bCanReimport);
	ASSERT_TRUE(Testing::WriteTextureDDS(File, 29, 2, 2, 2, Bytes, 1, 0, true));
	Factory->Reimport(*Cube, Complete);
	EXPECT_EQ(Completions, 5);
	ASSERT_TRUE(Result) << Result.Message;
	EXPECT_EQ(Cube->GetSource().GetTransparencyMask(), 32u);
	EXPECT_TRUE(UnloadPackage(CubePath, EAssetPackageUnloadPolicy::DiscardUnsaved));
}
