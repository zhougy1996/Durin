#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailPanel.h"
#include "TextureBuildSettingsDetails.h"
#include "MaterialParameterCollectionDetails.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureSource.h"
#include "Image/Image.h"
#include "Materials/MaterialParameterCollection.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
}

namespace
{
	constexpr std::array TextureControls{"Filter", "AddressX", "AddressY", "Usage", "bSRGB",
		"MaxResolution", "CompressionQuality", "AlphaMipMode", "AlphaCoverageThreshold"};
	constexpr size_t TextureRowCount = TextureControls.size() + 1; // Resource status
}

TEST(FAssetDetailCustomizationTests, PreservesTextureControlsAndCollectionDeclarations)
{
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	auto* Collection = Durin::NewObject<Durin::DMaterialParameterCollection>();
	const auto TextureLayout = Durin::CreateDetailLayoutBuilder();
	TextureLayout->ApplyCustomization(Texture, *Durin::TextureEditor::CreateTextureBuildSettingsDetails());
	EXPECT_EQ(TextureLayout->GetVisibleRowCount(), TextureRowCount);
	const auto Projected = Durin::PropertyEditor::BuildVisiblePropertyRows(*TextureLayout);
	ASSERT_EQ(Projected.size(), TextureControls.size());
	for (const char* Name : TextureControls)
	{
		auto* Property = Texture->GetClass()->FindPropertyByName(Name);
		ASSERT_NE(Property, nullptr);
		EXPECT_TRUE(TextureLayout->IsDefaultPropertySuppressed(Texture, *Property, 0));
		EXPECT_TRUE(std::ranges::any_of(Projected, [Property](const auto& Row) {
			return Row.GetMemberProperty() == Property && Row.GetHandle()->IsEditable();
		})) << Name;
	}
	const auto Search = Durin::CreateDetailLayoutBuilder("Alpha Mip Mode");
	Search->ApplyCustomization(Texture, *Durin::TextureEditor::CreateTextureBuildSettingsDetails());
	EXPECT_EQ(Search->GetVisibleRowCount(), 1u);
	Search->SetSearchText("Platform Bytes");
	const auto Rows = Durin::PropertyEditor::BuildVisibleDetailRows(*Search);
	ASSERT_EQ(Rows.size(), 1u);
	const auto& Status = std::get<Durin::PropertyEditor::FRetainedCustomRow>(Rows.front());
	EXPECT_EQ(Status.Owner.Get(), Texture);
	bool Current = true;
	const auto Content = Status.Content.Create({.bReadOnly = true, .IsCurrent = [&] { return Current; }});
	ASSERT_TRUE(Content.Widget && Content.Refresh);
	EXPECT_TRUE(Content.Refresh());
	Current = false;
	EXPECT_FALSE(Content.Refresh());
	const auto CollectionLayout = Durin::CreateDetailLayoutBuilder();
	CollectionLayout->ApplyCustomization(Collection, *Durin::MaterialEditor::CreateMaterialParameterCollectionDetails());
	EXPECT_EQ(CollectionLayout->GetVisibleRowCount(), 1u);
	EXPECT_TRUE(CollectionLayout->IsDefaultPropertySuppressed(Collection, *Collection->GetClass()->FindPropertyByName("Declarations"), 0));
	Durin::MarkObjectHierarchyAsGarbage(Texture);
	Durin::MarkObjectHierarchyAsGarbage(Collection);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FAssetDetailCustomizationTests, PreservesPreviewCancellationAndAssetUndoRedo)
{
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	// Undo deserializes the authored texture, including its bulk-data identity.
	auto Image = Durin::Image::FImage::TryCreate({.Width = 2, .Height = 2,
		.Format = Durin::Image::ERawImageFormat::RGBA8}, Durin::FByteBuffer(16, std::byte{42}));
	ASSERT_TRUE(Image);
	Durin::FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Image->GetView(), 4, 0, Durin::ETextureSourceCompression::Raw));
	Texture->SetSource(std::move(Source));
	auto* Collection = Durin::NewObject<Durin::DMaterialParameterCollection>();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	Durin::FPropertyViewContext Context{.ReportPropertyError = [&](std::string Message) { Error = Message; }};
	Durin::FPropertyView View;
	ASSERT_TRUE(View.HandleOwnerContext(Context, Texture));
	const auto TextureLayout = Durin::CreateDetailLayoutBuilder();
	TextureLayout->ApplyCustomization(Texture, *Durin::TextureEditor::CreateTextureBuildSettingsDetails());
	auto* Resolution = Texture->GetClass()->FindPropertyByName("MaxResolution");
	ASSERT_NE(Resolution, nullptr);
	const auto Target = Durin::FPropertyEditTarget::ForMember(Texture, Resolution);
	const uint32 Original = Texture->GetMaxResolution();
	const auto AssignResolution = [](Durin::FProperty* Property, void* Container, uint32 Index) {
		*Property->ContainerPtrToValuePtr<uint32>(Container, Index) = 512;
	};
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, Target, AssignResolution, true)) << Error;
	EXPECT_EQ(Texture->GetMaxResolution(), 512u);
	ASSERT_TRUE(View.FinishActiveEdit(&Context, Durin::PropertyEditor::EEditEndReason::Cancel));
	EXPECT_EQ(Texture->GetMaxResolution(), 512u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture->GetMaxResolution(), Original);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, Target, AssignResolution, false)) << Error;
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture->GetMaxResolution(), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Texture->GetMaxResolution(), 512u);
	ASSERT_TRUE(View.HandleOwnerContext(Context, Collection));
	const auto CollectionLayout = Durin::CreateDetailLayoutBuilder();
	CollectionLayout->ApplyCustomization(Collection, *Durin::MaterialEditor::CreateMaterialParameterCollectionDetails());
	auto* Declarations = Collection->GetClass()->FindPropertyByName("Declarations");
	ASSERT_NE(Declarations, nullptr);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, Durin::FPropertyEditTarget::ForMember(Collection, Declarations),
		[](Durin::FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<std::vector<Durin::FMaterialParameterCollectionDeclaration>>(Container, Index) = {
				{.Id = Durin::FGuid::NewGuid(), .Name = Durin::FName("Amount"), .Type = Durin::EMaterialParameterType::Scalar}};
		}, false)) << Error;
	EXPECT_EQ(Collection->GetDeclarations().size(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Collection->GetDeclarations().empty());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Collection->GetDeclarations().size(), 1u);
	EXPECT_TRUE(Collection->Validate());
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(Texture);
	Durin::MarkObjectHierarchyAsGarbage(Collection);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FAssetDetailCustomizationTests, DrawsBothLayoutsThroughTheSharedPropertyTable)
{
	class FCountingCollectionDetails final : public Durin::IDetailCustomization
	{
	public:
		auto CustomizeDetails(Durin::IDetailLayoutBuilder& Builder) -> void override
		{
			++BuildCount;
			Customization->CustomizeDetails(Builder);
		}

		uint32 BuildCount = 0;
		std::shared_ptr<Durin::IDetailCustomization> Customization =
			Durin::MaterialEditor::CreateMaterialParameterCollectionDetails();
	};

	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	auto* Collection = Durin::NewObject<Durin::DMaterialParameterCollection>();
	ImGuiContext* ImContext = ImGui::CreateContext();
	ASSERT_NE(ImContext, nullptr);
	ImGui::GetIO().DisplaySize = {1000.0f, 800.0f};
	ImGui::GetIO().IniFilename = nullptr;
	ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
	ImGui::GetIO().Fonts->Build();
	ImGui::NewFrame();
	ImGui::SetNextWindowSize({800.0f, 700.0f});
	ImGui::Begin("Asset Layout Rendering Test");
	const auto View = Durin::CreateDetailView();
	View->SetObject(Texture);
	auto& Registry = Durin::FDetailCustomizationRegistry::Get();
	const auto TextureRegistration = Registry.RegisterDetailCustomization(
		Texture->GetClass(), Durin::TextureEditor::CreateTextureBuildSettingsDetails());
	EXPECT_TRUE(TextureRegistration);
	const auto TextureResult = View->Draw({}, {
		.PropertyTableId = "TextureAssetDetailsRows"});
	EXPECT_TRUE(TextureResult.bOwnerReady);
	EXPECT_TRUE(TextureResult.bTableDrawn);
	EXPECT_EQ(TextureResult.VisibleRowCount, TextureRowCount);
	ImGui::End();
	ImGui::Render();

	EXPECT_TRUE(Registry.Unregister(TextureRegistration));
	const auto Customization = std::make_shared<FCountingCollectionDetails>();
	const auto Registration = Registry.RegisterDetailCustomization(Collection->GetClass(), Customization);
	EXPECT_TRUE(Registration);
	const auto DrawCollection = [&](std::string_view Search) {
		ImGui::NewFrame();
		ImGui::Begin("Asset Layout Rendering Test");
		View->SetObject(Collection);
		const auto Result = View->Draw({}, {
			.SearchText = Search,
			.PropertyTableId = "CollectionAssetDetailsRows",
			.bCacheLayout = true});
		ImGui::End();
		ImGui::Render();
		EXPECT_TRUE(Result.bOwnerReady);
		EXPECT_TRUE(Result.bTableDrawn);
		return Result.VisibleRowCount;
	};
	EXPECT_EQ(DrawCollection("Parameters"), 1u);
	EXPECT_EQ(DrawCollection("Parameters"), 1u);
	EXPECT_EQ(Customization->BuildCount, 1u);
	View->SetObject(nullptr);
	EXPECT_EQ(DrawCollection("Parameters"), 1u);
	EXPECT_EQ(Customization->BuildCount, 2u);
	EXPECT_EQ(DrawCollection("No matching field"), 0u);
	EXPECT_EQ(Customization->BuildCount, 2u);
	EXPECT_EQ(DrawCollection("Parameters"), 1u);
	EXPECT_EQ(Customization->BuildCount, 2u);
	EXPECT_TRUE(Registry.Unregister(Registration));
	EXPECT_EQ(DrawCollection("Parameters"), 1u);
	View->InvalidateLayoutCache();
	View->InvalidateLayoutCache();
	EXPECT_EQ(DrawCollection("Parameters"), 0u);
	View->SetObject(nullptr);

	ImGui::DestroyContext(ImContext);
	Durin::MarkObjectHierarchyAsGarbage(Texture);
	Durin::MarkObjectHierarchyAsGarbage(Collection);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
