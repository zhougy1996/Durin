#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Graph/MaterialFunctionPreviewController.h"
#include "MaterialDraftChanges.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MaterialEditor
{
	class DMaterialGraph;
	class FMaterialGraphCanvas;

	// Owns the editable function draft and its derived presentation.
	struct FMaterialFunctionEditingSession
	{
	private:
		TStrongObjectPtr<DMaterialFunction> Source;
		TStrongObjectPtr<DPackage> WorkingPackage;
		TStrongObjectPtr<DMaterialFunction> Working;
		std::pair<uint64, uint64> SourceRevision;
		FMaterialDraftChanges DraftChanges;
		bool bPublishing = false;

	public:
		TStrongObjectPtr<DMaterialGraph> Graph;
		std::unique_ptr<FMaterialGraphCanvas> Canvas;
		FMaterialFunctionPreviewController Preview;
		FMaterialFunctionEditingSession();
		~FMaterialFunctionEditingSession();
		auto GetSource() const -> DMaterialFunction* { auto* Object = Source.Get(); return IsValid(Object) ? Object : nullptr; }
		auto Function() const -> DMaterialFunction* { auto* Object = Working.Get(); return IsValid(Object) ? Object : nullptr; }
		auto Initialize(DMaterialFunction& Original, std::string& Error) -> bool;
		auto GetDraftChange() const -> EMaterialDraftChange;
		auto HasUnappliedChanges() const -> bool { return GetDraftChange() != EMaterialDraftChange::None; }
		auto IsPublishing() const -> bool { return bPublishing; }
		// A revision is available only while the draft is clean and idle.
		auto GetReloadableDraftRevision() const -> std::optional<uint64>;
		static auto ReadSourceRevision(DMaterialFunction& Asset) -> std::pair<uint64, uint64>;
		auto ReplaceReloadedSource(TStrongObjectPtr<DMaterialFunction> Replacement, std::pair<uint64, uint64> Revision) noexcept -> void;
		auto Publish(std::string& Error) -> bool;
		auto RefreshSourceRevision() -> void;
	};
}
