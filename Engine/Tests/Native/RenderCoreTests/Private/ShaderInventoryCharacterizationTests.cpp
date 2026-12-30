#include "ShaderLibraryTestSupport.h"
#include "Shader/Shader.h"
#include "Shader/ShaderData.h"
#include "gtest/gtest.h"

namespace Durin
{
	TEST(FShaderRuntimeInventoryTests,
		CanonicalFreezeFiltersEditorAndRejectsTargetReplacement)
	{
		FShaderOperationResult Error;
		FShaderRuntimeRequest Game = Testing::MakeLibraryRequest();
		Game.TargetPlatform = EShaderTargetPlatform::Invalid;
		Game.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration GameRegistration;
		Error = RegisterShaderRuntimeRequest(std::move(Game), EShaderRequestEligibility::GameAndEditor, GameRegistration);
		ASSERT_TRUE(GameRegistration.IsValid()) << std::string(Error.error());
		FShaderRuntimeRequest Editor = Testing::MakeLibraryRequest("Tests.EditorOnly");
		Editor.TargetPlatform = EShaderTargetPlatform::Invalid;
		Editor.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration EditorRegistration;
		Error = RegisterShaderRuntimeRequest(std::move(Editor), EShaderRequestEligibility::EditorOnly, EditorRegistration);
		ASSERT_TRUE(EditorRegistration.IsValid()) << std::string(Error.error());

		std::vector<FShaderRuntimeRequest> Inventory;
		ASSERT_TRUE((Error = FreezeShaderRuntimeInventory(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, Inventory))) << std::string(Error.error());
		const auto Primary = std::ranges::find(Inventory, "Tests.Primary", &FShaderRuntimeRequest::Name);
		ASSERT_NE(Primary, Inventory.end());
		EXPECT_EQ(Primary->Members.front().TypeName, "FTestFragment");
		EXPECT_EQ(std::ranges::find(Inventory, "Tests.EditorOnly", &FShaderRuntimeRequest::Name), Inventory.end());
		EXPECT_NE(std::ranges::find(Inventory, "ScatterUpload", &FShaderRuntimeRequest::Name), Inventory.end());
		EXPECT_FALSE((Error = FreezeShaderRuntimeInventory(EShaderTargetPlatform::Win64, EShaderTargetProfile::EditorValidation, Inventory)));
		EXPECT_FALSE((Error = GameRegistration.Reset()));
	}

	TEST(FShaderDataDomainTests,
		CookedDomainFailsOnMissingLibraryWithoutAuthoringFallback)
	{
		FShaderOperationResult Error;
		FShaderRuntimeRequest Request = Testing::MakeLibraryRequest();
		Request.TargetPlatform = EShaderTargetPlatform::Invalid;
		Request.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration Registration;
		Error = RegisterShaderRuntimeRequest(std::move(Request), EShaderRequestEligibility::GameAndEditor, Registration);
		ASSERT_TRUE(Registration.IsValid()) << std::string(Error.error());
#if DURIN_WITH_EDITOR
		EXPECT_FALSE((Error = InitializeShaderData(FShaderDataConfiguration::Authored())));
#endif

		const std::filesystem::path MissingRoot =
			std::filesystem::absolute("MissingShaderCookRoot").lexically_normal();
		ASSERT_TRUE((Error = InitializeShaderData(FShaderDataConfiguration::Cooked(MissingRoot)))) << std::string(Error.error());
		EXPECT_EQ(GetShaderDataDomain(), EShaderDataDomain::Cooked);
		EXPECT_EQ(GetRuntimeShaderTarget(), VulkanShaderTarget);
		FShaderMapBase Output;
		EXPECT_FALSE((Error = LoadCookedShaderRuntimeRequest("Tests.Primary", {}, Output)));
		ShutdownShaderData();
	}

	TEST(FShaderDataDomainTests, MacOSCookedDomainKeepsTargetAndReportsMissingLibrary)
	{
		const std::filesystem::path MissingRoot =
			std::filesystem::absolute("MissingMetalShaderCookRoot").lexically_normal();
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = InitializeShaderData(FShaderDataConfiguration::Cooked(
			MissingRoot, EShaderTargetPlatform::MacOS))))
			<< std::string(Error.error());
		EXPECT_EQ(GetShaderDataDomain(), EShaderDataDomain::Cooked);
		EXPECT_EQ(GetRuntimeShaderTarget(), MetalLibraryShaderTarget);
		FShaderMapBase Output;
		EXPECT_FALSE((Error = LoadCookedShaderRuntimeRequest("Absent", {}, Output)));
		ShutdownShaderData();
	}
}
