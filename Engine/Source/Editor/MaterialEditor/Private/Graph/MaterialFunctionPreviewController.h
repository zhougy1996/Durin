#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "MaterialFunctionPreview.h"

namespace Durin::MaterialEditor
{
	class FMaterialPreview;

	// Owns a function draft's derived material, output selection, and viewport.
	class FMaterialFunctionPreviewController
	{
	public:
		~FMaterialFunctionPreviewController();
		auto Initialize(DMaterialFunction& Function, std::string_view WindowId) -> std::expected<void, std::string>;
		MATERIALEDITOR_API auto SelectOutput(const FGuid& Id) -> bool;
		MATERIALEDITOR_API auto RequestRefresh() -> void;
		MATERIALEDITOR_API auto Refresh() -> void;
		auto Retire() -> void;
		auto SetVisible(bool bVisible) -> void;
		auto GetMaterial() const -> DMaterial* { return HasConfiguredOutput() ? Material.Get() : nullptr; }
		auto GetViewport() const -> std::shared_ptr<FMaterialPreview> { return HasConfiguredOutput() ? Viewport : nullptr; }

		auto GetOutput() const -> FGuid { return Output; }
		auto GetConfiguration() const -> const FMaterialGraphCommandResult* { return Configuration ? &*Configuration : nullptr; }
		MATERIALEDITOR_API auto GetCompileDiagnostics() const -> std::span<const FMaterialProgramDiagnostic>;

	private:
		auto ReconcileOutput(const FMaterialFunctionSignature& Signature) -> void;
		auto HasConfiguredOutput() const -> bool { return Configuration && static_cast<bool>(*Configuration); }

		TWeakObjectPtr<DMaterialFunction> Working;
		TStrongObjectPtr<DPackage> PreviewPackage;
		TStrongObjectPtr<DMaterial> Material;
		std::shared_ptr<FMaterialPreview> Viewport;
		FMaterialFunctionPreviewInvalidation Invalidation;
		FGuid Output;
		std::optional<FMaterialGraphCommandResult> Configuration;
	};
}
