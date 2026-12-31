#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Materials/MaterialGraphChanges.h"
#include "Materials/Material.h"

namespace Durin::MaterialEditor
{
	class DMaterialGraph;
	class FMaterialGraphCanvas;
	class FMaterialPreview;

	// Owns a transient base-material working copy. Publication keeps source identity
	// and refuses to overwrite an externally edited source material.
	class FMaterialEditingSession
	{
	public:
		FMaterialEditingSession();
		~FMaterialEditingSession();
		auto Initialize(DMaterial& Source, std::string& Error) -> bool;
		auto GetWorkingMaterial() const -> DMaterial* { auto* Object = Working.Get(); return IsValid(Object) ? Object : nullptr; }
		auto GetSource() const -> DMaterial* { auto* Object = Source.Get(); return IsValid(Object) ? Object : nullptr; }
		auto GetDraftChange() const -> std::optional<EMaterialGraphChange> { return PendingChange; }
		auto HasUnappliedChanges() const -> bool { return PendingChange.has_value(); }
		// A revision is available only while the draft is clean and idle.
		auto GetReloadableDraftRevision() const -> std::optional<uint64>;
		static auto ReadSourceRevision(DMaterial& Asset) -> uint64;
		auto ReplaceReloadedSource(TStrongObjectPtr<DMaterial> Replacement, uint64 Revision) noexcept -> void;
		auto Apply(std::string& Error) -> bool;
		auto CompilePreview() -> void;
		auto CancelPreview() -> void;
		auto TickPreview(bool Live, std::chrono::steady_clock::time_point Now = std::chrono::steady_clock::now()) -> void;

		TStrongObjectPtr<DMaterialGraph> Graph;
		std::unique_ptr<FMaterialGraphCanvas> Canvas;
		std::shared_ptr<FMaterialPreview> Preview;

	private:
		auto CheckSource(std::string& Error) const -> bool;
		TStrongObjectPtr<DMaterial> Source;
		TStrongObjectPtr<DPackage> WorkingPackage;
		TStrongObjectPtr<DMaterial> Working;
		FDelegateHandle WorkingChangeHandle;
		uint64 ObservedContent = 0;
		std::optional<std::chrono::steady_clock::time_point> PreviewDeadline;
		uint64 SourceRevision = 0;
		std::optional<EMaterialGraphChange> PendingChange;
		bool bPublishing = false;
	};
}
