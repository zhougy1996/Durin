#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "MaterialDraftChanges.h"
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
		auto Initialize(DMaterial& Source, EMaterialEditCompileMode Mode,
			std::string& Error) -> bool;
		auto GetWorkingMaterial() const -> DMaterial* { auto* Object = Working.Get(); return IsValid(Object) ? Object : nullptr; }
		auto GetSource() const -> DMaterial* { auto* Object = Source.Get(); return IsValid(Object) ? Object : nullptr; }
		auto GetDraftChange() const -> EMaterialDraftChange;
		auto HasUnappliedChanges() const -> bool { return GetDraftChange() != EMaterialDraftChange::None; }
		// A revision is available only while the draft is clean and idle.
		auto GetReloadableDraftRevision() const -> std::optional<uint64>;
		static auto ReadSourceRevision(DMaterial& Asset) -> uint64;
		auto ReplaceReloadedSource(TStrongObjectPtr<DMaterial> Replacement, uint64 Revision) noexcept -> void;
		// Finishes compilation for this draft before publishing semantic changes.
		auto FinishAndApply(std::string& Error) -> bool;

		TStrongObjectPtr<DMaterialGraph> Graph;
		std::unique_ptr<FMaterialGraphCanvas> Canvas;
		std::shared_ptr<FMaterialPreview> Preview;

	private:
		auto CheckSource(std::string& Error) const -> bool;
		TStrongObjectPtr<DMaterial> Source;
		TStrongObjectPtr<DPackage> WorkingPackage;
		TStrongObjectPtr<DMaterial> Working;
		FDelegateHandle WorkingChangeHandle;
		uint64 SourceRevision = 0;
		FMaterialDraftChanges DraftChanges;
		bool bPublishing = false;
	};
}
