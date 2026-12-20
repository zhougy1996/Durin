#include "AssetForge/Builtins/SceneImportDialogState.h"

#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Package.h"
#include "AssetTools/IAssetTools.h"
#include "DObject/DObjectGlobals.h"
#include "Asset/AssetPicker.h"
#include "Import/ImportDialogSupport.h"
#include "Materials/Material.h"
#include "MonaImGui.h"

namespace Durin::AssetForge::Builtins
{
	FSceneImportDialogState::~FSceneImportDialogState() { ResetSession(); }

	auto FSceneImportDialogState::TryOpen() -> bool
	{
		if (Execution && (!Execution->IsDone() || bCompletionPending)) return false;
		if (Session && Session->GetProgress().Phase != EAssetImportPhase::Ready
			&& Session->GetProgress().Phase != EAssetImportPhase::Completed) return false;
		ResetSession();
		MaterialOptions = {};
		OutputPreview = {};
		return true;
	}

	auto FSceneImportDialogState::ResetSession() -> void
	{
		if (Execution) Execution->OnDone({});
		bCompletionPending = false;
		bPreviewDirty = true;
		Session.reset();
		Execution.reset();
	}

	auto FSceneImportDialogState::Tick() -> FAssetImportStatus*
	{
		if (Session && Session->GetProgress().Phase != EAssetImportPhase::Completed)
		{
			Session->Tick();
			if (Session->GetProgress().Phase == EAssetImportPhase::Completed) bCompletionPending = true;
		}
		return Execution ? Execution.get() : static_cast<FAssetImportStatus*>(Session.get());
	}

	auto FSceneImportDialogState::Submit(const FPackagePath& Directory, const FImportDialogCallbacks& Callbacks) -> void
	{
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		if (!Session || !Session->ConfigureTask(*Task, Directory, MaterialOptions)) return;
		auto Submission = IAssetTools::Get().ImportAssetAsync(*Task);
		if (!Submission)
		{
			Callbacks.Report(Submission.error());
			return;
		}
		Execution = std::move(*Submission);
		Session.reset();
		Execution->OnDone([this](const FImportResult&) { bCompletionPending = true; });
	}

	auto FSceneImportDialogState::DrawMaterials(const FPackagePath& Directory, bool bCanPreview,
		bool bAllowExisting, const FImportDialogCallbacks& Callbacks) -> void
	{
		ImGui::SeparatorText("Materials");
		constexpr const char* Modes[] = {"Create Materials", "Create Material Instances", "Use Existing Material"};
		const auto DrawSelection = [&](FSceneMaterialSelection& Selection) {
			int Mode = static_cast<int>(Selection.Mode);
			if (ImGui::Combo("Mode", &Mode, Modes, bAllowExisting ? 3 : 2))
			{
				Selection.Mode = static_cast<ESceneMaterialImportMode>(Mode);
				bPreviewDirty = true;
			}
			if (Selection.Mode == ESceneMaterialImportMode::CreateMaterials) return;

			const bool bParent = Selection.Mode == ESceneMaterialImportMode::CreateInstances;
			auto& MaterialPath = bParent ? Selection.ParentMaterialPath : Selection.ExistingMaterialPath;
			if (bParent) ImGui::TextUnformatted("Parent material");
			const auto Picker = AssetPicker::Draw({
				.RequiredClass = bParent ? DMaterial::StaticClass() : DMaterialInterface::StaticClass(),
				.ClassPolicy = bParent ? EAssetClassPolicy::Exact : EAssetClassPolicy::Derived,
				.AssignmentMode = EAssetAssignmentMode::AssetPath,
				.CurrentSelectionPath = MaterialPath,
				.SearchText = MaterialSearch,
				.AssignPathSelection = [&](std::string_view Path, std::string&) {
					MaterialPath = Path;
					bPreviewDirty = true;
					return true;
				}});
			if (!Picker.Error.empty()) Callbacks.Report(Picker.Error);
			if (bParent) ImGui::TextDisabled("Instance overrides use matching parameter names and types.");
		};
		DrawSelection(MaterialOptions.Default);
		if (!OutputPreview.Materials.empty())
		{
			ImGui::BeginChild("SceneMaterials", ImVec2(0, MonaImGui::ScaleUI(240)), ImGuiChildFlags_Borders);
			for (const auto& Row : OutputPreview.Materials)
			{
				ImGui::PushID(Row.StableIdentity.c_str());
				ImGui::SeparatorText(Row.SourceName.empty() ? "Unnamed material" : Row.SourceName.c_str());
				ImGui::TextWrapped("%s", Row.AssetPath.ToString().c_str());
				ImGui::TextWrapped("%s", bPreviewDirty ? "Selections changed; refresh preview." : Row.Message.c_str());
				if (Row.bPreserved)
				{
					ImGui::TextDisabled("Existing %s", Row.Selection.Mode == ESceneMaterialImportMode::CreateInstances ? "Material Instance" : "Material");
					if (!Row.Selection.ParentMaterialPath.empty()) ImGui::TextWrapped("Parent: %s", Row.Selection.ParentMaterialPath.c_str());
				}
				else
				{
					auto Override = std::ranges::find(MaterialOptions.Overrides, Row.StableIdentity, &FSceneMaterialOverride::StableIdentity);
					bool bOverride = Override != MaterialOptions.Overrides.end();
					if (ImGui::Checkbox("Override default", &bOverride))
					{
						if (bOverride)
						{
							MaterialOptions.Overrides.push_back({Row.StableIdentity, MaterialOptions.Default});
							Override = std::prev(MaterialOptions.Overrides.end());
						}
						else MaterialOptions.Overrides.erase(Override);
						bPreviewDirty = true;
					}
					if (bOverride) DrawSelection(Override->Selection);
				}
				ImGui::PopID();
			}
			ImGui::EndChild();
		}
		if (bCanPreview && bPreviewDirty && Session
			&& Session->GetProgress().Phase == EAssetImportPhase::Ready)
		{
			OutputPreview = Session->PreviewOutputs(Directory, MaterialOptions);
			bPreviewDirty = false;
		}
	}
}
