#pragma once

#include "CoreMinimal.h"

#include "AssetCompatibilityAudit.h"
#include "AssetMaintenance/CanonicalResave.h"

namespace Durin { class MWidget; }

namespace Durin::MainFrame
{
	// On-demand project upgrade flow; host updates advance work independently of visibility.
	class FAssetCompatibilityWindow
	{
	public:
		using FRevealAsset = std::function<void(const FPackagePath&)>;

		auto Open(FRevealAsset RevealAsset, std::function<void()> Close) -> std::shared_ptr<MWidget>;
		// Updates jobs even while hidden; changing projects retires the previous work.
		auto Tick(std::string_view ProjectFile, bool bAllowAssetWrites) -> void;
		auto Defer() -> void;
		auto ProjectChanged() -> void;

	private:
		friend struct FAssetCompatibilityWindowTestAccess;
		struct FView;
		std::shared_ptr<FView> View;
		auto SetPreview(FAssetCanonicalResavePlan Plan) -> void;
		auto DiscardPreview() -> void;
		auto CanApply() const -> bool;
		auto RefreshCatalog() -> bool;
		auto RunAudit() -> void;
		auto PreviewCanonicalResave() -> void;
		auto BeginCanonicalResave() -> void;
		auto TickCanonicalResave() -> void;

		FAssetCompatibilityAuditModel Audit;
		std::optional<uint64> ReconciledCatalogRevision;
		FPackagePath SelectedPath;
		std::string ActiveProjectFile;
		std::string WindowMessage;
		std::string MaintenanceMessage;
		bool bShowUnchangedAssets = false;
		bool bAllowAssetWrites = false;
		std::optional<FAssetCanonicalResavePlan> PreviewMaintenancePlan;
		std::optional<FAssetCanonicalResaveSelection> PreviewMaintenanceSelection;
		std::optional<FAssetCanonicalResavePlan> PendingMaintenancePlan;
		size_t ReadyCount = 0;
		size_t BlockedCount = 0;
		size_t MaintenanceCompleted = 0;
		bool bCancelMaintenance = false;
	};
}
