#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "DObject/StrongObjectPtr.h"
#include "EdMode.h"

namespace Durin { class DEditorEngine; }

namespace Durin::LevelEditor
{
	class FEditorModeTools
	{
	public:
		DURINED_API FEditorModeTools();
		DURINED_API ~FEditorModeTools();
		FEditorModeTools(const FEditorModeTools&) = delete;
		FEditorModeTools& operator=(const FEditorModeTools&) = delete;
		DURINED_API auto Activate(std::string_view Id, ILevelEditor& Editor) -> bool;
		DURINED_API auto Synchronize(ILevelEditor& Editor) -> void;
		DURINED_API auto Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
			FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool;
		DURINED_API auto DeactivateAllModes(ILevelEditor* Editor = nullptr) -> void;
		// Drops a mode whose owner is being destroyed after a failed deactivation.
		DURINED_API auto ForgetEditor(const ILevelEditor& Editor) -> void;
		auto GetActiveModeId() const -> std::string_view { return ActiveMode ? std::string_view(ActiveMode->GetModeInfo().Id) : std::string_view{}; }
		auto GetActiveMode() const -> DEdMode* { return ActiveMode.Get(); }

	private:
		void ExitActiveMode(ILevelEditor& Editor, bool bDeactivating);
		TStrongObjectPtr<DEdMode> ActiveMode;
		ILevelEditor* LastEditor = nullptr;
	};
} // namespace Durin::LevelEditor

namespace Durin
{
	// Returns the actual host-owned Level Editor mode manager.
	DURINED_API auto GLevelEditorModeTools(DEditorEngine& Editor) -> LevelEditor::FEditorModeTools&;
}
