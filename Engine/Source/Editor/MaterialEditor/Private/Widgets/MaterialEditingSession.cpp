#include "Widgets/MaterialEditingSession.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialShaderMap.h"
#include "Graph/MaterialGraphCanvas.h"
#include "MaterialEditingWorkingPackage.h"
#include "MaterialGraph.h"

#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "DObject/Package.h"
#include "Templates/GuardValue.h"

namespace Durin::MaterialEditor
{
	FMaterialEditingSession::FMaterialEditingSession() = default;

	FMaterialEditingSession::~FMaterialEditingSession()
	{
		if (Working && WorkingChangeHandle.IsValid()) Working->GetGraphChanges().Unsubscribe(WorkingChangeHandle);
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
		SourceRevision = ReadSourceRevision(*Source);
		auto Package = CreateWorkingPackage(*InSource.GetPackage(), "__MaterialEditorPreview");
		if (!Package) { Error = std::move(Package.error()); return false; }
		WorkingPackage = std::move(*Package);
		const auto Copy = InSource.DuplicateForEditing(*WorkingPackage);
		if (!Copy) { Error = Copy.error(); return false; }
		Working.Reset(*Copy);
		Graph.Reset(DMaterialGraph::Create(*Working));
		WorkingPackage->ClearDirty();
		WorkingChangeHandle = Working->GetGraphChanges().Subscribe([this](EMaterialGraphChange Change) {
			if (!PendingChange || Change == EMaterialGraphChange::Graph) PendingChange = Change;
			// Transactions restore the package dirty bit independently of Apply.
			if (!GIsTransacting) WorkingPackage->MarkDirty();
		});
		CompilePreview();
		return true;
	}

	auto FMaterialEditingSession::GetReloadableDraftRevision() const -> std::optional<uint64>
	{
		if (!IsValid(Working.Get()) || bPublishing || HasUnappliedChanges()) return std::nullopt;
		return Working->GetGraphChanges().GetEditRevision();
	}

	auto FMaterialEditingSession::ReadSourceRevision(DMaterial& Asset) -> uint64
	{
		return Asset.GetGraphChanges().GetEditRevision();
	}

	auto FMaterialEditingSession::ReplaceReloadedSource(TStrongObjectPtr<DMaterial> Replacement, uint64 Revision) noexcept -> void
	{
		Source = std::move(Replacement);
		SourceRevision = Revision;
	}

	auto FMaterialEditingSession::CheckSource(std::string& Error) const -> bool
	{
		if (!GetSource() || !GetWorkingMaterial() || !Source->GetPackage())
		{
			Error = "The source material is no longer available.";
			return false;
		}
		if (ReadSourceRevision(*Source) != SourceRevision)
		{
			Error = "The source material changed outside this document. Discard or reopen before applying.";
			return false;
		}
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
		if (bPublishing)
		{
			Error = "Material publication is in progress.";
			return false;
		}
		if (!CheckSource(Error)) return false;
		if (!PendingChange)
		{
			WorkingPackage->ClearDirty();
			return true;
		}
		const auto DraftRevision = Working->GetGraphChanges().GetEditRevision();
		const TGuardValue Publishing(bPublishing, true);
		const bool bSemantic = PendingChange == EMaterialGraphChange::Graph;
		// Only the engine fallback must remain renderable across publication.
		if (bSemantic && Source->GetObjectPath() == DMaterial::DefaultMaterialObjectPath)
		{
			CompilePreview();
			FAssetCompilingManager::Get().FinishCompilationForObject(*Working);
			if (!CheckSource(Error)) return false;
			const auto Map = Working->GetGameThreadShaderMap();
			if (Working->GetGraphChanges().GetEditRevision() != DraftRevision || !Map || !Map->IsCompleteDefaultSurface())
			{
				Error = "The default material requires a complete opaque fallback surface for the current draft.";
				return false;
			}
		}
		const auto [X, Y] = Working->GetRootPosition();
		{
			FScopedMaterialGraphChange GraphBatch(*Source);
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
			else
			{
				Source->SetMaterialGraphPresentation(Working->GetMaterialGraphPresentation());
				Source->SetRootPosition(X, Y);
			}
			if (Source->GetGraphChanges().GetEditRevision() != SourceRevision)
				Source->GetPackage()->MarkDirty();
			SourceRevision = Source->GetGraphChanges().GetEditRevision();
		}
		// Publication listeners can edit the draft while the source is being updated.
		if (Working->GetGraphChanges().GetEditRevision() == DraftRevision)
		{
			PendingChange.reset();
			WorkingPackage->ClearDirty();
		}
		return true;
	}
}
