#pragma once

#include "CoreMinimal.h"

#include "Import/ImportDialogSupport.h"
#include "Import/MeshCoordinateImportModel.h"

#include "StaticMeshEditorAPI.h"
#include "Widgets/MControls.h"

namespace Durin { class MWindow; }

namespace Durin::StaticMeshEditor
{
	// Creates one geometry-only StaticMesh without Scene materials or textures.
	class STATICMESHEDITOR_API FStaticMeshImportDialog : public std::enable_shared_from_this<FStaticMeshImportDialog>
	{
	public:
		explicit FStaticMeshImportDialog(FImportDialogCallbacks InCallbacks);
		~FStaticMeshImportDialog();
		FStaticMeshImportDialog(const FStaticMeshImportDialog&) = delete;
		auto operator=(const FStaticMeshImportDialog&) -> FStaticMeshImportDialog& = delete;

		auto Open(std::string_view DestinationDirectory = {}) -> void;
		auto Tick(bool bAllowAssetMutation, const std::function<bool()>& CanMutate) -> bool;

	private:
		friend struct FStaticMeshImportDialogTestAccess;
		auto BrowseSource() -> void;
		auto SelectSource(std::string Filename) -> void;
		auto BrowseDestination() -> void;
		auto CreateContent() -> std::shared_ptr<MWidget>;
		auto RefreshForm(bool bAllowAssetMutation, const std::function<bool()>& CanMutate = {}) -> bool;
		auto Import(const FPackagePath& AssetPath) -> void;
		auto SetError(std::string Message) -> void;
		auto FinishImport(const std::function<bool()>& CanMutate) -> bool;
		struct FOperationState;
		std::shared_ptr<FOperationState> Operation;

		std::string Project;
		FImportDialogCallbacks Callbacks;
		FImportDialogDestinationModel Destination;
		std::shared_ptr<MWindow> Window;
		std::shared_ptr<MWidget> Form;
		std::shared_ptr<MWidget> Axes;
		std::shared_ptr<MComboBox> Preset;
		std::array<std::shared_ptr<MComboBox>, 3> AxisPickers;
		std::shared_ptr<MEllipsisLabel> Source;
		std::shared_ptr<MLabel> Status;
		std::shared_ptr<MButton> BrowseButton;
		std::shared_ptr<MScrollBox> Scroll;
		std::shared_ptr<MEditableText> Path;
		std::shared_ptr<MButton> Submit;
		std::shared_ptr<MButton> Cancel;
		std::string SourcePath;
		std::string LastError;
		bool bCloseRequested = false;
		bool bImported = false;
		enum class ERequest { None, BrowseSource, BrowseDestination, Import };
		ERequest Request = ERequest::None;
		FMeshCoordinateImportModel Coordinates;
	};
} // namespace Durin::StaticMeshEditor
