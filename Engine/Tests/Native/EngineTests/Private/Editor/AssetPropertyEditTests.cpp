#include "PropertyEditor/PropertyHandle.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureSource.h"
#include "Image/Image.h"
#include "Materials/MaterialParameterCollection.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

TEST(FAssetPropertyEditTests, PreservesPreviewCancellationAndAssetUndoRedo)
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
	auto* Resolution = Texture->GetClass()->FindPropertyByName("MaxResolution");
	ASSERT_NE(Resolution, nullptr);
	const auto Target = Durin::FPropertyEditTarget::ForMember(Texture, Resolution);
	const uint32 Original = Texture->GetMaxResolution();
	const auto AssignResolution = [](Durin::FProperty* Property, void* Container, uint32 Index) {
		*Property->ContainerPtrToValuePtr<uint32>(Container, Index) = 512;
	};
	auto EditedHandle = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(EditedHandle->SetValueFromCallback(AssignResolution, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Texture->GetMaxResolution(), 512u);
	ASSERT_TRUE(EditedHandle->CancelInteractiveChange());
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Texture->GetMaxResolution(), Original);
	ASSERT_TRUE(Durin::PropertyEditor::MakePropertyHandle(Target)->SetValueFromCallback(AssignResolution) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture->GetMaxResolution(), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Texture->GetMaxResolution(), 512u);
	auto* Declarations = Collection->GetClass()->FindPropertyByName("Declarations");
	ASSERT_NE(Declarations, nullptr);
	ASSERT_TRUE(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Collection, Declarations))->SetValueFromCallback([](Durin::FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<std::vector<Durin::FMaterialParameterCollectionDeclaration>>(Container, Index) = {
				{.Id = Durin::FGuid::NewGuid(), .Name = Durin::FName("Amount"), .Type = Durin::EMaterialParameterType::Scalar}};
		}) == Durin::PropertyEditor::FPropertyAccess::Success);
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
