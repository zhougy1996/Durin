#include "Toolkits/GenericAssetEditor.h"

#include "DObject/Package.h"
#include "Misc/MountPaths.h"
#include "Toolkits/DetailsAssetToolkit.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngine.h"

namespace Durin
{
	namespace
	{
		auto IsWritable(const DObject& Object) -> bool
		{
			const auto* Package = Object.GetPackage();
			if (!Package) return true;
			const auto Mount = FMountPaths::FindMountForVirtualPath(Package->GetPackagePath());
			return !Mount || Mount->Mount->bContentWritable;
		}

		class FGenericAssetToolkit final : public FDetailsAssetToolkit
		{
			auto GetToolkitId() const -> const FAssetEditorToolkitId& override { return Type; }
			FAssetEditorToolkitId Type{"GenericAssetEditor"};
		};
	}

	auto FDetailsAssetToolkit::PostInitAssetEditor() -> void
	{
		FMonaAssetEditorToolkit::PostInitAssetEditor();
		Session.BindEditor(GetAssetEditorSubsystem()->GetEditor());
	}

	auto FDetailsAssetToolkit::OnActivateAsset(DObject& Object) -> void
	{
		Error.clear();
		FMonaAssetEditorToolkit::OnActivateAsset(Object);
	}

	auto FDetailsAssetToolkit::CanEditAssets() const -> bool
	{
		auto* Active = GetActiveAsset();
		return !Active || IsWritable(*Active);
	}

	auto FDetailsAssetToolkit::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return IsWritable(Object) && Session.CanSave(&Object);
	}

	auto FDetailsAssetToolkit::OnSaveAsset(DObject& Object) -> bool
	{
		Error.clear();
		return IsWritable(Object) && FinishActivePropertyEdit(true)
			&& Session.Save(&Object, {}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FDetailsAssetToolkit::OnDiscardAsset(DObject& Object) -> bool
	{
		return RequestDeactivate() && Session.Discard(&Object, {},
			[this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FDetailsAssetToolkit::CreatePanels() -> FAssetEditorPanels
	{
		auto Tools = std::make_shared<MHorizontalBox>();
		Save = MButton::Create("Save", [Weak = weak_from_this()] {
			if (auto Self = Weak.lock(); Self && Self->CanSaveCurrent()) Self->SaveCurrent();
		});
		Tools->AddChild(Save, {}, {.Padding = {8, 4, 8, 4}});
		Description = std::make_shared<MWrappedLabel>("");
		Tools->AddChild(Description, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Issue = std::make_shared<MWrappedLabel>("", &FMonaStyles::Alert);
		return {.Toolbar = Tools, .DocumentStatus = Issue};
	}

	auto FDetailsAssetToolkit::UpdatePanels(DObject& Asset) -> void
	{
		Save->SetEnabled(CanSaveCurrent());
		Description->SetText(DescribeAsset(Asset));
		Issue->SetText(!Error.empty() ? Error : IsReadOnly() ? "Read-only" : "");
	}

	DGenericAssetEditor::DGenericAssetEditor(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DGenericAssetEditor::CreateToolkit() -> std::shared_ptr<FAssetEditorToolkit>
	{ return std::make_shared<FGenericAssetToolkit>(); }
}
