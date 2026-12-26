#include "FactoryImportTestSupport.h"
#include "DObject/Package.h"
#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"
#include "AssetForge/Builtins/StaticMeshFactory.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "StaticMesh/StaticMeshImportSettings.h"
#include "AssetForge/Builtins/ImportedScene.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Texture/TextureCubeFactoryTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "Import/EditorReimportHandler.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#include "AssetForge/Builtins/VolumeTextureImportData.h"
#include "AssetForge/Builtins/VolumeTextureFactory.h"
#include "Texture/VolumeTexture.h"
#include "StaticMesh/StaticMesh.h"
#include "Texture/Texture2D.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "AssetTools/IAssetTools.h"
#include "EncodedSourceSnapshot.h"
#include "Texture/TextureCube.h"
#include "TextureTestSupport.h"
#include "Texture/VolumeTextureFactoryTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	auto InitializeSingleAssetImportTests() -> std::filesystem::path
	{
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "SingleAssetImportStage2";
		static const bool Initialized = [&] {
			Durin::Testing::RemoveTestWorkDirectory(Root);
			Durin::Testing::RegisterMountPointForTests(
				"/SingleAssetStage2/", Root.generic_string() + "/");
			return true;
		}();
		(void)Initialized;
		return Root;
	}

}

TEST(FAssetForgeBuiltinsImageSourcePolicyTests, KeepsCodecCapabilitySeparateFromAssetAdmission)
{
	using namespace Durin::AssetForge::Builtins;
	EXPECT_TRUE(IsTexture2DSourceExtension(".PNG"));
	EXPECT_FALSE(IsTexture2DSourceExtension(".hdr"));
	EXPECT_TRUE(IsTextureCubeFaceSourceExtension(".tga"));
	EXPECT_FALSE(IsTextureCubeFaceSourceExtension(".hdr"));
	EXPECT_TRUE(IsTextureCubePanoramaSourceExtension(".hdr"));
	EXPECT_FALSE(IsTextureCubePanoramaSourceExtension(".gif"));
	EXPECT_TRUE(IsSceneSurfaceImageEncodingSupported(EImportedImageEncoding::Png));
	EXPECT_FALSE(IsSceneSurfaceImageEncodingSupported(
		static_cast<EImportedImageEncoding>(255)));
}

TEST(FSingleAssetImportTests, ReimportsGeometryDirectlyFromFamilyImportData)
{
	InitializeSingleAssetImportTests();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "SingleAssetStaticMeshDdc");
	const std::filesystem::path Source =
		std::filesystem::path(DURIN_TEST_DATA_DIR) / "Triangle.obj";
	Durin::Testing::TFactoryImportResult<Durin::DStaticMesh> Imported = Durin::AssetForge::Builtins::ImportStaticMeshForTest(
		Source.generic_string(), "/SingleAssetStage2/Geometry");
	ASSERT_TRUE(Imported) << Imported.Message;
	const auto* ImportData = dynamic_cast<const Durin::AssetForge::Builtins::DStaticMeshImportData*>(
		Imported.Asset->GetAssetImportData());
	ASSERT_NE(ImportData, nullptr);
	const Durin::FSourceFile* ImportedSource =
		ImportData->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	EXPECT_FALSE(ImportedSource->Hint.empty());
	Durin::FReimportResult Reimported;
	Durin::FReimportManager::Reimport(*Imported.Asset, {},
		[&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Imported.Asset);
	ASSERT_TRUE(Reimported) << Reimported.Message;
	EXPECT_NE(Imported.Asset->GetRenderData(), nullptr);
	ASSERT_NE(Imported.Asset->GetAssetImportData(), nullptr);
	EXPECT_NE(Imported.Asset->GetAssetImportData()->GetSourceData().FindByRole("source"), nullptr);
}

TEST(FSingleAssetImportTests, FailedFamilyFactoriesDiscardTheirFormalPackages)
{
	const std::filesystem::path Root = InitializeSingleAssetImportTests();
	const std::array<uint8, 4> InvalidBytes{1, 2, 3, 4};
	const std::filesystem::path VolumeSource = Root / "Invalid.png";
	const std::filesystem::path MeshSource = Root / "Invalid.obj";
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		std::as_bytes(std::span{InvalidBytes}), VolumeSource));
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		std::as_bytes(std::span{InvalidBytes}), MeshSource));

	const auto Volume = Durin::AssetForge::Builtins::ImportVolumeTextureForTest(
		VolumeSource.generic_string(), "/SingleAssetStage2/InvalidVolume", {
			.SliceWidth = 1, .SliceHeight = 1, .Depth = 1,
			.TilesX = 1, .TilesY = 1});
	const auto Mesh = Durin::AssetForge::Builtins::ImportStaticMeshForTest(
		MeshSource.generic_string(), "/SingleAssetStage2/InvalidMesh");
	EXPECT_FALSE(Volume);
	EXPECT_FALSE(Mesh);

	for (const std::string_view PathText : {
		"/SingleAssetStage2/InvalidVolume",
		"/SingleAssetStage2/InvalidMesh"})
	{
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(PathText, Path));
		EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	}
}

TEST(FSingleAssetImportTests, ReimportsPanoramaTextureCubeFromCapturedBytes)
{
	InitializeSingleAssetImportTests();
	FScopedDerivedDataCacheRoot CacheRoot(
		Durin::Testing::GetTestWorkDirectory() / "SingleAssetTextureCubeDdc");
	const std::filesystem::path Source = std::filesystem::path(DURIN_TEST_DATA_DIR)
		/ "EquirectangularPanorama" / "AnalyticalLDR.tga";
	Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Imported = Durin::AssetForge::Builtins::ImportTextureCubePanoramaForTest(
		Source.generic_string(), "/SingleAssetStage2/Panorama");
	ASSERT_TRUE(Imported) << Imported.Message;
	const auto* ImportData = Imported.Asset->GetAssetImportData();
	ASSERT_NE(ImportData, nullptr);
	EXPECT_EQ(Imported.Asset->GetSourceLayout(),
		Durin::ETextureCubeSourceLayout::EquirectangularPanorama);
	ASSERT_NE(ImportData->GetSourceData().FindByRole("panorama"), nullptr);
	Durin::FReimportResult Reimported;
	Durin::FReimportManager::Reimport(*Imported.Asset, {},
		[&](Durin::FReimportResult Result) { Reimported = std::move(Result); });
	ASSERT_TRUE(Reimported) << Reimported.Message;
	EXPECT_EQ(Imported.Asset->GetSourceLayout(),
		Durin::ETextureCubeSourceLayout::EquirectangularPanorama);
	EXPECT_NE(Imported.Asset->GetPlatformData(), nullptr);
}

TEST(FSingleAssetImportTests, DerivedStateValidationChecksBaseBeforeEmptyStateShortcuts)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	FStaticMeshImportDataState Mesh;
	FVolumeTextureImportDataState Volume;
	ASSERT_TRUE(Mesh.Validate());
	ASSERT_TRUE(Volume.Validate());
	++Mesh.SchemaVersion;
	++Volume.SchemaVersion;
	EXPECT_EQ(Mesh.Validate().error().Code, EAssetImportDataError::UnsupportedSchema);
	EXPECT_EQ(Volume.Validate().error().Code, EAssetImportDataError::UnsupportedSchema);
	Volume.SchemaVersion = AssetImportDataSchemaVersion;
	Volume.Depth = 1;
	const auto Validation = Volume.Validate();
	EXPECT_EQ(Validation.error().Code, EAssetImportDataError::ModuleRejected);
}

TEST(FSingleAssetImportTests, StaticMeshAcceptsOptionalLODProvenanceAndRejectsUnknownLevels)
{
	InitializeSingleAssetImportTests();
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	FStaticMeshImportDataState State;
	State.SourceData.Sources = {
		{.Role = "source", .ContentHashLow = 1, .ContentHashHigh = 2, .ByteCount = 1},
		{.Role = "lod3", .ContentHashLow = 3, .ContentHashHigh = 4, .ByteCount = 1}};
	State.SourceData.Normalize();
	EXPECT_TRUE(State.Validate());
	State.SourceData.Sources.front().Role = "lod8";
	State.SourceData.Normalize();
	EXPECT_FALSE(State.Validate());
}

TEST(FSingleAssetImportTests, DerivedValidationRejectsInvalidAxisAtlasAndRole)
{
	InitializeSingleAssetImportTests();
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const FSourceFile Source{.Role = "source", .ContentHashLow = 1, .ContentHashHigh = 2, .ByteCount = 1};
	FStaticMeshImportDataState Mesh;
	Mesh.SourceData.Sources = {Source};
	Mesh.ImportSettings.RightAxis = EStaticMeshImportAxis::PositiveX;
	const auto InvalidMesh = Mesh.Validate();
	EXPECT_EQ(InvalidMesh.error().Code, EAssetImportDataError::ModuleRejected);
	Mesh.ImportSettings = {};
	ASSERT_TRUE(Mesh.Validate());
	auto* MeshData = NewObject<DStaticMeshImportData>();
	ASSERT_NE(MeshData, nullptr);
	MeshData->SetState(Mesh);
	const DAssetImportData& Base = *MeshData;
	EXPECT_TRUE(Base.Validate());

	FVolumeTextureImportDataState Volume;
	Volume.SourceData.Sources = {Source};
	Volume.SliceWidth = 4;
	Volume.SliceHeight = 8;
	Volume.Depth = 5;
	Volume.TilesX = 2;
	Volume.TilesY = 2;
	const auto InvalidAtlas = Volume.Validate();
	EXPECT_EQ(InvalidAtlas.error().Code, EAssetImportDataError::ModuleRejected);
	Volume.Depth = 4;
	ASSERT_TRUE(Volume.Validate());
	Volume.SourceData.Sources[0].Role = "other";
	const auto InvalidRole = Volume.Validate();
	EXPECT_EQ(InvalidRole.error().Code, EAssetImportDataError::ModuleRejected);
	Volume.SourceData.Sources.clear();
}

TEST(FSingleAssetImportTests, FactorySourceAdmissionReportsDiagnosticBeforeDiscard)
{
	const auto Root = InitializeSingleAssetImportTests();
	const auto Missing = Root / "MissingSource.obj";
	const auto Unsupported = Root / "UnsupportedSource.txt";
	const std::array<uint8, 1> Bytes{0};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(std::as_bytes(std::span{Bytes}), Unsupported));
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/SingleAssetStage2/SourceRejection", Path));
	for (const auto& Source : {Missing, Unsupported})
	{
		auto* Factory = Durin::NewObject<Durin::AssetForge::Builtins::DStaticMeshFactory>(
			Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
		std::string ResultError;
		Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
			if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
		});
		const auto Result = Durin::Testing::ImportFactoryAssetForTest(Path, Durin::DStaticMesh::StaticClass(), Source.generic_string(), Factory, &ResultFeedback);
		EXPECT_FALSE(Result);
		EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
		EXPECT_FALSE(ResultError.empty());
		EXPECT_NE(ResultError.find(Source.generic_string()), std::string::npos);
	}
}

TEST(FSingleAssetImportTests, FactoryReportsInvalidSettingsBeforeDiscard)
{
	InitializeSingleAssetImportTests();
	const auto Source = std::filesystem::path(DURIN_TEST_DATA_DIR) / "Triangle.obj";
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/SingleAssetStage2/SettingsRejection", Path));
	auto* Factory = Durin::NewObject<Durin::AssetForge::Builtins::DStaticMeshFactory>(
		Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
	Durin::FStaticMeshImportSettings Settings;
	Settings.RightAxis = Settings.ForwardAxis;
	Factory->SetImportSettings(Settings);
	std::string ResultError;
	Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
		if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
	});
	const auto Result = Durin::Testing::ImportFactoryAssetForTest(Path, Durin::DStaticMesh::StaticClass(), Source.generic_string(), Factory, &ResultFeedback);
	EXPECT_FALSE(Result);
	EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
	EXPECT_FALSE(ResultError.empty());
	EXPECT_NE(ResultError.find(Durin::FormatStaticMeshImportSettingsError(Settings.Validate().error())), std::string::npos);
}

TEST(FSingleAssetImportTests, VolumeFactoryRetainsDiagnosticAfterPackageDiscard)
{
	const auto Root = InitializeSingleAssetImportTests();
	const auto Source = Root / "InvalidDomainSource.png";
	const std::array<std::byte, 2> Bytes{std::byte{1}, std::byte{2}};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(Bytes, Source));
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/SingleAssetStage2/DomainFailure", Path));
	for (const bool InvalidSettings : {true, false})
	{
		auto* Factory = Durin::NewObject<Durin::AssetForge::Builtins::DVolumeTextureFactory>(
			Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transient);
		Factory->SetImportSettings({.SliceWidth = InvalidSettings ? 0u : 1u,
			.SliceHeight = 1, .Depth = 1, .TilesX = 1, .TilesY = 1});
		const auto Expected = InvalidSettings
			? Durin::AssetForge::Builtins::FormatVolumeTextureImportSettingsError(Factory->GetImportSettings().Validate().error())
			: "Volume texture atlas is not PNG data.";
		std::string ResultError;
		Durin::FFeedbackContext ResultFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
			if (Level >= Durin::ELogLevel::Error) { if (!ResultError.empty()) ResultError += "\n"; ResultError += Message; }
		});
		const auto Result = Durin::Testing::ImportFactoryAssetForTest(Path, Durin::DVolumeTexture::StaticClass(), Source.generic_string(), Factory, &ResultFeedback);
		EXPECT_FALSE(Result);
		EXPECT_EQ(Durin::FindResidentPackage(Path), nullptr);
		EXPECT_EQ(ResultError, Expected);
	}
}

TEST(FSingleAssetImportTests, TexturePreparationReturnsOwnedCaptureAndTranslationDiagnostics)
{
	const auto Root = InitializeSingleAssetImportTests();
	using namespace Durin::AssetForge::Builtins;
	const auto MissingPath = Root / "MissingPreparation.png";
	const auto Missing = PrepareTexture2DImport(MissingPath.generic_string());
	ASSERT_FALSE(Missing);
	EXPECT_FALSE(Missing.error().empty());
	const auto InvalidPath = Root / "InvalidPreparation.png";
	const std::array<std::byte, 2> Bytes{std::byte{1}, std::byte{2}};
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(Bytes, InvalidPath));
	const auto Invalid = PrepareTexture2DImport(InvalidPath.generic_string());
	ASSERT_FALSE(Invalid);
	EXPECT_FALSE(Invalid.error().empty());
	EXPECT_NE(Invalid.error(), Missing.error());
	EXPECT_FALSE(Missing.error().empty());
}

TEST(FSingleAssetImportTests, TextureTasksBuildOnlyOverwritesBeforePublication)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto Root = InitializeSingleAssetImportTests();
	const auto File = Root / "Overwrite.png";
	WriteTextureFixture(File);
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto* Factory = NewObject<DTexture2DFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	Task->Inputs.Factory = Factory;
	Task->Inputs.DestinationPath = "/SingleAssetStage2";
	Task->Inputs.DestinationName = "Overwrite";
	Task->Inputs.Filename = File.generic_string();
	Task->Inputs.bReplaceExisting = true;
	auto Import = [&]() {
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		return Task->GetObjects().empty() ? nullptr : Cast<DTexture2D>(Task->GetObjects().front());
	};
	auto* First = Import();
	ASSERT_TRUE(First);
	EXPECT_FALSE(First->IsAsyncCacheComplete());
	ASSERT_TRUE(First->FinishCachePlatformData(10.0));
	ASSERT_EQ(First->GetUsage(), ETextureUsage::Color);
	Factory->SetImportSettings({.Usage = ETextureUsage::DataMask});
	Task->Inputs.Filename = (Root / "MissingOverwrite.png").generic_string();
	EXPECT_FALSE(Import());
	Task->Inputs.Filename = File.generic_string();
	for (bool ReplaceSettings : {false, true})
	{
		Task->Inputs.bReplaceExistingSettings = ReplaceSettings;
		if (ReplaceSettings) WriteTextureFixture(File);
		else WriteNpotTextureFixture(File);
		auto* Replacement = Import();
		ASSERT_TRUE(Replacement);
		ASSERT_TRUE(Replacement->IsAsyncCacheComplete());
		ASSERT_TRUE(Replacement->HasPlatformData());
		EXPECT_EQ(Replacement->GetUsage(), ReplaceSettings ? ETextureUsage::DataMask : ETextureUsage::Color);
		EXPECT_EQ(Replacement->GetSource().GetWidth(), ReplaceSettings ? 2u : 5u);
	}
	Task->Inputs.DestinationName = "AfterOverwrite";
	auto* Next = Import();
	ASSERT_TRUE(Next);
	EXPECT_EQ(Next->GetUsage(), ETextureUsage::DataMask);
	EXPECT_FALSE(Next->IsAsyncCacheComplete());
	ASSERT_TRUE(Next->FinishCachePlatformData(10.0));
}

TEST(FSingleAssetImportTests, VolumeOverwriteRetainsAtlasLayoutOnlyForTheRequestedTask)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	const auto File = InitializeSingleAssetImportTests() / "Atlas.png";
	WriteTextureFixture(File);
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto* Factory = NewObject<DVolumeTextureFactory>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	Task->Inputs.Factory = Factory;
	Task->Inputs.DestinationPath = "/SingleAssetStage2";
	Task->Inputs.DestinationName = "Atlas";
	Task->Inputs.Filename = File.generic_string();
	Task->Inputs.bReplaceExisting = true;
	Factory->SetImportSettings({.SliceWidth = 1, .SliceHeight = 1, .Depth = 2, .TilesX = 2, .TilesY = 1});
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	Factory->SetImportSettings({.SliceWidth = 2, .SliceHeight = 1, .Depth = 1, .TilesX = 1, .TilesY = 1});
	for (bool ReplaceSettings : {false, true})
	{
		Task->Inputs.bReplaceExistingSettings = ReplaceSettings;
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		ASSERT_EQ(Task->GetObjects().size(), 1u);
		const auto* Volume = Cast<DVolumeTexture>(Task->GetObjects().front());
		ASSERT_TRUE(Volume);
		EXPECT_EQ(Volume->GetSource().GetDepth(), ReplaceSettings ? 1u : 2u);
		EXPECT_EQ(Factory->GetImportSettings().Depth, 1u);
	}
}

TEST(FSingleAssetImportTests, TasksPreserveOrReplaceAuthoredSettingsWithoutMutatingConfiguredFactory)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	InitializeSingleAssetImportTests();
	FScopedDerivedDataCacheRoot CacheRoot(Testing::GetTestWorkDirectory() / "ImportTaskSettingsDdc");
	TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient));
	auto* Factory = NewObject<DStaticMeshFactory>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transient);
	const auto OriginalSettings = FStaticMeshImportSettings::MakeDurin();
	const auto IncomingSettings = FStaticMeshImportSettings::MakeYUpNegativeZForward();
	Factory->SetImportSettings(OriginalSettings);
	Task->Inputs.Factory = Factory;
	Task->Inputs.Filename = (std::filesystem::path(DURIN_TEST_DATA_DIR) / "Triangle.obj").generic_string();
	Task->Inputs.DestinationPath = "/SingleAssetStage2"; Task->Inputs.DestinationName = "TaskSettings";
	IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
	ASSERT_EQ(Task->GetObjects().size(), 1u);
	auto* Mesh = Cast<DStaticMesh>(Task->GetObjects().front());
	ASSERT_NE(Mesh, nullptr);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	const FObjectKey OriginalKey(Mesh);
	Factory->SetImportSettings(IncomingSettings);
	for (const bool ReplaceSettings : {false, true})
	{
		Task->Inputs.bReplaceExistingSettings = ReplaceSettings;
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		EXPECT_TRUE(Task->GetObjects().empty());
		EXPECT_EQ(OriginalKey.ResolveObjectPtr(), Mesh);
		const auto* Data = dynamic_cast<const DStaticMeshImportData*>(Mesh->GetAssetImportData());
		ASSERT_NE(Data, nullptr); EXPECT_EQ(Data->GetImportSettings(), OriginalSettings);
	}
	Task->Inputs.bReplaceExisting = true;
	for (const bool ReplaceSettings : {false, true})
	{
		Task->Inputs.bReplaceExistingSettings = ReplaceSettings;
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		ASSERT_EQ(Task->GetObjects().size(), 1u);
		Mesh = Cast<DStaticMesh>(Task->GetObjects().front()); ASSERT_NE(Mesh, nullptr);
		FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
		const auto* Data = dynamic_cast<const DStaticMeshImportData*>(Mesh->GetAssetImportData());
		ASSERT_NE(Data, nullptr);
		EXPECT_EQ(Data->GetImportSettings(), ReplaceSettings ? IncomingSettings : OriginalSettings);
		EXPECT_EQ(Factory->GetImportSettings(), IncomingSettings);
	}
}
