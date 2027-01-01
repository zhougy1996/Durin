#include "Toolkits/GenericAssetEditor.h"

#include "DObject/Package.h"
#include "Misc/MountPaths.h"
#include "Toolkits/DetailsAssetToolkit.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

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
		auto Tools = MNew<MHorizontalBox>({});
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FDetailsAssetToolkit>(shared_from_this()));
		auto Save = MNew<MButton>({.Caption = "Save", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->CanSaveCurrent()) Self->SaveCurrent();
		}});
		Save->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return Self && Self->CanSaveCurrent();
		}));
		Tools->AddSlot({.Content = Save, .Layout = {.Padding = {8, 4, 8, 4}}});
		auto Issue = MNew<MWrappedLabel>({.Text = "", .Role = "Alert"});
		Issue->SetText(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
			auto Self = Weak.lock();
			if (!Self) return {};
			if (!Self->Error.empty()) return Self->Error;
			return Self->IsReadOnly() ? "Read-only" : "";
		}));
		return {.Toolbar = Tools, .DocumentStatus = Issue};
	}

	DGenericAssetEditor::DGenericAssetEditor(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DGenericAssetEditor::CreateToolkit() -> std::shared_ptr<FAssetEditorToolkit>
	{ return std::make_shared<FGenericAssetToolkit>(); }
}
