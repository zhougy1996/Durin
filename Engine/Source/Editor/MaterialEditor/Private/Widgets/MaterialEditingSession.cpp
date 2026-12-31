#include "Widgets/MaterialEditingSession.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialShaderMap.h"
#include "Graph/MaterialGraphCanvas.h"
#include "MaterialEditingWorkingPackage.h"
#include "MaterialGraph.h"

#include "Asset/AssetCompilingManager.h"
#include "DObject/Package.h"
#include "Materials/MaterialGraphChanges.h"

namespace Durin::MaterialEditor
{
	FMaterialEditingSession::FMaterialEditingSession() = default;

	FMaterialEditingSession::~FMaterialEditingSession()
	{
		if (Working) FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Working);
	}

	auto FMaterialEditingSession::Initialize(DMaterial& InSource, std::string& Error) -> bool
	{
		if (Working || !InSource.GetPackage())
		{
			Error = "A material working copy requires a source package.";
			return false;
		}
		Source.Reset(&InSource);
		SourceWatch = std::make_unique<FMaterialEditWatch>(InSource);
		auto Package = CreateWorkingPackage(*InSource.GetPackage(), "__MaterialEditorPreview");
		if (!Package) { Error = std::move(Package.error()); return false; }
		WorkingPackage = std::move(*Package);
		const auto Copy = InSource.DuplicateForEditing(*WorkingPackage);
		if (!Copy) { Error = Copy.error(); return false; }
		Working.Reset(*Copy);
		Graph.Reset(DMaterialGraph::Create(*Working));
		ObserveDraft();
		CompilePreview();
		return true;
	}

	auto FMaterialEditingSession::CompilePreview() -> void
	{
		PreviewDeadline.reset();
		ObservedContent = Working->GetMaterialContentRevision();
		RequestMaterialRecompile(*Working);
	}

	auto FMaterialEditingSession::CancelPreview() -> void
	{
		PreviewDeadline.reset();
		ObservedContent = Working->GetMaterialContentRevision();
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Working);
	}

	auto FMaterialEditingSession::TickPreview(bool Live, std::chrono::steady_clock::time_point Now) -> void
	{
		if (!Live)
		{
			PreviewDeadline.reset();
			return;
		}
		// Observe changes from graph edits, undo and external dependencies alike.
		const auto Content = Working->GetMaterialContentRevision();
		if (std::exchange(ObservedContent, Content) != Content)
			PreviewDeadline = Now + std::chrono::milliseconds(400);
		if (PreviewDeadline && Now >= *PreviewDeadline) CompilePreview();
	}

	auto FMaterialEditingSession::Apply(std::string& Error) -> bool
	{
		return ApplyDraft(Error, [&](EMaterialGraphChange Change) {
			const bool bSemantic = Change == EMaterialGraphChange::Graph;
			// Only the engine fallback must remain renderable across publication.
			if (bSemantic && Source->GetObjectPath() == DMaterial::DefaultMaterialObjectPath)
			{
				CompilePreview();
				FAssetCompilingManager::Get().FinishCompilationForObject(*Working);
				if (!CheckSource(Error)) return false;
				const auto Map = Working->GetGameThreadShaderMap();
				if (HasUnappliedChanges() || !Map || !Map->IsCompleteDefaultSurface())
				{
					Error = "The default material requires a complete opaque fallback surface for the current draft.";
					return false;
				}
			}
			if (bSemantic)
			{
				const auto Result = Source->ApplyMaterialGraph(*Working);
				if (!Result)
				{
					Error = Result.Diagnostics.empty() ? "The material changes could not be applied to the source."
						: Result.Diagnostics.front().Message;
					return false;
				}
			}
			else Source->SetMaterialGraphPresentation(Working->GetMaterialGraphPresentation(), Working->GetRootPosition());
			return true;
		});
	}
}
