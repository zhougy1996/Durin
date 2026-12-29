#include "EditorHostFixture.h"
#include "AssetRegistry/Catalog.h"
#include "Console/ConsoleCommand.h"
#include "Modules/ModuleManager.h"

namespace Durin
{
	using FAssetToolsCommandTests = Testing::FEditorHostFixture;

	TEST_F(FAssetToolsCommandTests, RedirectorFixupAcceptsBothModes)
	{
		ASSERT_TRUE(FModuleManager::Get().LoadModule("AssetTools"));
		auto& Registry = FConsoleCommandRegistry::Get();
		ASSERT_TRUE(Registry.Execute("help asset.fixup_redirectors").bSuccess);
		EXPECT_FALSE(Registry.Execute("asset.fixup_redirectors invalid").bSuccess);
		// Exercise both modes only against a fixture with no redirectors.
		for (const auto& [Path, Data] : CaptureAssetCatalogSnapshot().Assets)
			ASSERT_FALSE(std::ranges::any_of(Data.TopLevelAssets, &FAssetData::IsRedirector));
		EXPECT_TRUE(Registry.Execute("asset.fixup_redirectors rewrite-only").bSuccess);
		EXPECT_TRUE(Registry.Execute("asset.fixup_redirectors rewrite-and-delete").bSuccess);
	}
}
