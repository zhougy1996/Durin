#pragma once

#include "CoreMinimal.h"
#include "TickableEditorObject.h"

#include "AssetCompatibilityAudit.h"
#include "AssetMaintenance/CanonicalResave.h"

namespace Durin { class MWidget; }

namespace Durin::MainFrame
{
	// The audit and confirmed writes belong to the editor session, independent of the window.
	class FAssetCompatibilityWindow final : public FTickableEditorObject
	{
	public:
		using FRevealAsset = std::function<void(const FPackagePath&)>;

		FAssetCompatibilityWindow(DEditorEngine& InEditor, std::function<bool()> InCanWrite)
			: Editor(InEditor), CanWrite(std::move(InCanWrite)) {}
		auto Open(FRevealAsset RevealAsset, std::function<void()> Close) -> std::shared_ptr<MWidget>;
		auto Close() -> void;

	private:
		auto GetTickableEditor() const -> DEditorEngine* override { return &Editor; }
		auto IsTickable() const -> bool override;
		auto Tick(float) noexcept -> void override;
		auto ReconcileCatalog() -> void;
		DEditorEngine& Editor;
		std::function<bool()> CanWrite;
		struct FView;
		std::shared_ptr<FView> View;
		auto SetPreview(FAssetCanonicalResavePlan Plan) -> void;
		auto DiscardPreview() -> void;
		auto CanApply() const -> bool;
		auto RunAudit() -> void;
		auto PreviewCanonicalResave() -> void;
		auto BeginCanonicalResave() -> void;
		auto TickCanonicalResave() -> void;

		FAssetCompatibilityAuditModel Audit;
		std::optional<uint64> ReconciledCatalogRevision;
		FPackagePath SelectedPath;
		std::string WindowMessage;
		std::string MaintenanceMessage;
		bool bShowUnchangedAssets = false;
		std::optional<FAssetCanonicalResavePlan> PreviewMaintenancePlan;
		std::optional<FAssetCanonicalResaveSelection> PreviewMaintenanceSelection;
		std::optional<FAssetCanonicalResavePlan> PendingMaintenancePlan;
		size_t ReadyCount = 0;
		size_t BlockedCount = 0;
		size_t MaintenanceCompleted = 0;
		bool bCancelMaintenance = false;
	};
}
