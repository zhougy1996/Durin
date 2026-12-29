#include "FMaterialEditor.h"
#include "MaterialEditorUI.h"

#include "Settings/MaterialEditorProfileSettings.h"
#include "Widgets/MaterialEditingSession.h"
#include "Materials/Material.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		// Snapshot only the exposed preferences, never the per-asset graph viewport map.
		struct FMaterialPreferences
		{
			bool bAutoCompile = true;
			bool bPreview = true;
			bool bDetails = true;
			bool bParameters = true;
			bool bDiagnostics = false;
		};
		auto Capture(const FMaterialEditorProfileSettings& Settings) -> FMaterialPreferences
		{
			return {Settings.bAutoCompile, Settings.bPreviewVisible, Settings.bDetailsVisible,
				Settings.bParametersVisible, Settings.bDiagnosticsVisible};
		}
		auto Apply(FMaterialEditorProfileSettings& Settings, const FMaterialPreferences& Values) -> void
		{
			Settings.bAutoCompile = Values.bAutoCompile;
			Settings.bPreviewVisible = Values.bPreview;
			Settings.bDetailsVisible = Values.bDetails;
			Settings.bParametersVisible = Values.bParameters;
			Settings.bDiagnosticsVisible = Values.bDiagnostics;
		}
	}

	auto FMaterialEditor::SetAutoCompile(bool bEnabled) -> void
	{
		ProfileSettings->bAutoCompile = bEnabled;
		if (const auto Session = GetMaterialSession())
			if (auto* Material = Session->GetWorkingMaterial())
			{
				const auto Mode = bEnabled ? EMaterialEditCompileMode::Automatic : EMaterialEditCompileMode::Manual;
				if (Material->GetEditCompileMode() == Mode) return;
				Material->SetEditCompileMode(Mode);
				if (bEnabled) Material->UpdatePreviewMaterial();
			}
	}

	auto DescribeMaterialEditorPreferences(FMaterialEditorProfileSettings& Settings, ISettingsForm& Form,
		std::function<void(bool)> OnCompileChanged) -> void
	{
		auto Toggle = [&](const char* Label, bool FMaterialEditorProfileSettings::* Member) {
			Form.Toggle(Label, Settings.*Member, [&Settings, Member, OnCompileChanged](bool Value) {
				const bool Previous = Settings.*Member;
				Settings.*Member = Value;
				if (!Settings.Save())
				{
					Settings.*Member = Previous;
					return false;
				}
				if (Member == &FMaterialEditorProfileSettings::bAutoCompile && OnCompileChanged) OnCompileChanged(Value);
				return true;
			});
		};
		if (OnCompileChanged)
		{
			Form.Section("Compilation");
			Toggle("Automatically compile preview", &FMaterialEditorProfileSettings::bAutoCompile);
		}
		Form.Section("Panels");
		Toggle("Show preview", &FMaterialEditorProfileSettings::bPreviewVisible);
		Toggle("Show details", &FMaterialEditorProfileSettings::bDetailsVisible);
		Toggle("Show parameters", &FMaterialEditorProfileSettings::bParametersVisible);
		Toggle("Show diagnostics", &FMaterialEditorProfileSettings::bDiagnosticsVisible);
	}

	auto ResetMaterialEditorPreferences(FMaterialEditorProfileSettings& Settings, bool ResetCompilation) -> bool
	{
		const auto Previous = Capture(Settings);
		FMaterialPreferences Defaults;
		if (!ResetCompilation) Defaults.bAutoCompile = Previous.bAutoCompile;
		Apply(Settings, Defaults);
		if (!Settings.Save(true)) { Apply(Settings, Previous); return false; }
		return true;
	}

	auto FMaterialEditor::DescribePreferences(ISettingsForm& Form) -> void
	{
		DescribeMaterialEditorPreferences(*ProfileSettings, Form, [this](bool Enabled) { SetAutoCompile(Enabled); });
	}

	auto FMaterialEditor::ResetPreferences() -> bool
	{
		if (!ResetMaterialEditorPreferences(*ProfileSettings, true)) return false;
		SetAutoCompile(true);
		return true;
	}
}
