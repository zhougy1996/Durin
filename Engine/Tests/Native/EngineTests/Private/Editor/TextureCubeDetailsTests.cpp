#include "DObject/Class.h"
#include "NativeTaskEnvironment.h"
#include "NativePackageUnloadTestSupport.h"
#include "ContentBrowser/TextureCubeDetails.h"
#include "ContentBrowserDataSubsystem.h"
#include "Editor/EditorEngineTestSupport.h"
#include "DObject/StrongObjectPtr.h"

#include "AssetRegistry/Publication.h"
#include "Source/SourceReferenceIndex.h"
#include "Asset/Load.h"
#include "Asset/Mutation.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "NativeTestSupport.h"
#include "Texture/TextureCube.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "Texture/TextureCubeFactoryTestSupport.h"

#include <gtest/gtest.h>


namespace Durin::TextureEditor
{
	TEST(FTextureCubeDetailsTests, ReadsTextureCubeDetailsFromRegistryWithoutPackage)
	{
		Durin::Testing::FScopedTaskEnvironment Tasks;
		FModuleManager::Get().LoadModuleChecked("TextureCompressor");
		FModuleManager::Get().LoadModuleChecked("ContentBrowserData");
		FModuleManager::Get().LoadModuleChecked("ContentBrowserAssetDataSource");
		FModuleManager::Get().LoadModuleChecked("ContentBrowser");
		struct FEditorScope
		{
			TStrongObjectPtr<DEditorEngine> Editor{NewObject<DEditorEngine>()};
			~FEditorScope() { Editor->PreExit(); }
		} EditorScope;
		FEditorEngineTestAccess::StartEditorWithInitializedAssets(*EditorScope.Editor);
		const std::filesystem::path Root =
			Testing::GetTestWorkDirectory() / "ContentBrowserTextureCubeDetails";
		std::error_code Error;
		Testing::RemoveTestWorkDirectory(Root, Error);
		std::filesystem::create_directories(Root / "Content");
		const std::array Definitions{
			FMountPoint{
				.VirtualRoot = "/ContentBrowserTextureCubeDetails/",
				.Owner = EMountOwner::Test,
				.Root = Root / "Content",
				.bAutoScan = true,
				.bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
		FPackagePath CubePath;
		ASSERT_TRUE(FPackagePath::TryCreate(
			"/ContentBrowserTextureCubeDetails/Sky", CubePath));
		constexpr std::array<std::string_view, TextureCubeFaceCount> FaceNames{
			"PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ"};
		std::array<std::string, TextureCubeFaceCount> FaceFiles;
		for (size_t Index = 0; Index < FaceFiles.size(); ++Index)
			FaceFiles[Index] = (std::filesystem::path(DURIN_TEST_DATA_DIR)
				/ "SkyBoxConvention" / std::format("{}.png", FaceNames[Index])).generic_string();
		const Durin::Testing::TFactoryImportResult<Durin::DTextureCube> Imported =
			AssetForge::Builtins::ImportTextureCubeFacesForTest(
				FaceFiles, CubePath.ToString());
		ASSERT_TRUE(Imported) << Imported.Message;
		const std::filesystem::path PackagePath = Root / "Content/Sky.dasset";
		ASSERT_TRUE(UnloadPackage(CubePath));
		ASSERT_EQ(FindResidentPackage(CubePath), nullptr);

		const auto Saved = FindPackageExact(CubePath);
		ASSERT_TRUE(Saved);
		auto Package = *Saved;
		ASSERT_EQ(Package.TopLevelAssets.size(), 1u);
		auto Other = Package.TopLevelAssets.front();
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(CubePath, "Other", Other.AssetPath));
		Other.TagsAndValues["SourceLayout"] = "EquirectangularPanorama";
		Other.TagsAndValues["AssetImportData"] = R"({"panorama":"Sky.hdr"})";
		Other.TagsAndValues["PanoramaFaceDimension"] = "0";
		Other.TagsAndValues["PanoramaExposureEV"] = "1.5";
		Package.TopLevelAssets.insert(Package.TopLevelAssets.begin(), Other);
		AssetsSaved({Package});

		// Registry-only details must still work while the file is absent.
		ASSERT_TRUE(std::filesystem::remove(PackagePath));
		std::string PresentationError;
		auto Presentation = ContentBrowser::RegisterAssetTypeExtras({
			.AssetClassName = DTextureCube::StaticClass()->GetQualifiedName().ToString(),
			.Details = MakeTextureCubeDetailsProvider()}, PresentationError);
		ASSERT_TRUE(Presentation.IsValid()) << PresentationError;
		ContentBrowser::FExtensionContext Context;
		Context.CatalogRevision = GetAssetCatalogRevision();
		auto* BrowserData = EditorScope.Editor->GetEditorSubsystem<DContentBrowserDataSubsystem>();
		ASSERT_NE(nullptr, BrowserData);
		BrowserData->EnumerateItemsUnderPath("/ContentBrowserTextureCubeDetails/",
			{.Kind = ContentBrowser::EContentBrowserItemKind::Asset},
			[&](ContentBrowser::FContentBrowserItem&& Item) {
				Context.Selection.push_back(std::move(Item));
				return true;
			});
		ASSERT_EQ(2u, Context.Selection.size());
		if (Context.Selection.front().GetItemName() == "Other")
			std::swap(Context.Selection.front(), Context.Selection.back());
		auto Panorama = std::move(Context.Selection.back());
		Context.Selection.pop_back();
		const auto Rows = ContentBrowser::CaptureSelectionDetails(Context);
		const auto Source = std::ranges::find(Rows, "Source", &ContentBrowser::FDetailRow::Label);
		ASSERT_NE(Source, Rows.end());
		EXPECT_EQ(Source->Value, "6 of 6 face sources");
		EXPECT_EQ(FindResidentPackage(CubePath), nullptr);
		for (const auto* Label : {"Source Size", "Dimensions", "Source Format", "Source Mips", "Output"})
		{
			const auto Row = std::ranges::find(Rows, Label, &ContentBrowser::FDetailRow::Label);
			ASSERT_NE(Row, Rows.end()) << Label;
			EXPECT_FALSE(Row->Value.empty());
		}
		Context.Selection.front() = std::move(Panorama);
		const auto PanoramaRows = ContentBrowser::CaptureSelectionDetails(Context);
		for (const auto& [Label, Value] : {std::pair{"Source", "Sky.hdr"}, {"Input Range", "Radiance HDR"},
			{"Face Override", "Auto"}, {"Exposure", "+1.5 EV"}})
		{
			const auto Row = std::ranges::find(PanoramaRows, Label, &ContentBrowser::FDetailRow::Label);
			ASSERT_NE(Row, PanoramaRows.end()) << Label;
			EXPECT_EQ(Row->Value, Value);
		}
		Package.TopLevelAssets.back().TagsAndValues["AssetImportData"] = R"({"left":"Sky.hdr","right":"Sky.hdr"})";
		AssetsSaved({Package});
		FSourceReferenceIndex Index;
		Index.Refresh();
		const auto References = Index.FindReferences("Sky.hdr");
		ASSERT_EQ(References.size(), 2u);
		EXPECT_EQ(References.front(), Other.AssetPath);
		EXPECT_EQ(References.back(), Saved->TopLevelAssets.front().AssetPath);
	}
}
