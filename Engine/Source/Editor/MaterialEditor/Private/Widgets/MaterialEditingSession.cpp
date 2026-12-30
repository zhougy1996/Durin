#include "Widgets/MaterialEditingSession.h"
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

	auto FMaterialEditingSession::Initialize(DMaterial& InSource,
		EMaterialEditCompileMode Mode, std::string& Error) -> bool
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
		Working->SetEditCompileMode(Mode);
		Graph.Reset(DMaterialGraph::Create(*Working));
		WorkingPackage->ClearDirty();
		DraftChanges.RecordApplied(DraftChanges.Read(*Working));
		// Transient objects skip normal package dirtying. Replay restores the recorded dirty bit itself.
		WorkingChangeHandle = Working->GetGraphChanges().Subscribe(*Working, [this](const FMaterialGraphChangeSet&) {
			if (!GIsTransacting && Working->GetGraphChanges().GetEditRevision() != DraftChanges.GetAppliedRevision())
				WorkingPackage->MarkDirty();
		});
		Working->CompileEdits();

		return true;
	}

	auto FMaterialEditingSession::GetDraftChange() const -> EMaterialDraftChange
	{
		return IsValid(Working.Get()) ? DraftChanges.Read(*Working).Change : EMaterialDraftChange::None;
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

	auto FMaterialEditingSession::FinishAndApply(std::string& Error) -> bool
	{
		if (bPublishing)
		{
			Error = "Material publication is in progress.";
			return false;
		}
		if (!CheckSource(Error)) return false;
		const auto Draft = DraftChanges.Read(*Working);
		if (Draft.Change == EMaterialDraftChange::None)
		{
			WorkingPackage->ClearDirty();
			return true;
		}
		const TGuardValue Publishing(bPublishing, true);
		const bool bSemantic = Draft.Change == EMaterialDraftChange::Semantic;
		if (bSemantic)
		{
			const auto* Preview = Working->GetMaterialResource();
			if (Working->HasUnsubmittedEdits() || !Preview || (!Preview->HasPendingCompilation() && !Preview->HasCurrentShaderMap()))
				Working->CompileEdits();
			FAssetCompilingManager::Get().FinishCompilationForObject(*Working);
			if (!CheckSource(Error)) return false;
			if (Working->GetGraphChanges().GetEditRevision() != Draft.Revision)
			{
				Error = "The draft changed while Apply was compiling it. Apply the latest edits again.";
				return false;
			}
			if (const auto* Result = Working->GetMaterialResource(); !Result || !Result->HasCurrentShaderMap())
			{
				Error = "Apply requires a successful compilation of the current preview. Compile the latest edits and retry.";
				return false;
			}
		}
		const auto [X, Y] = Working->GetRootPosition();
		{
			FScopedMaterialGraphChange GraphBatch(*Source);
			if (bSemantic)
			{
				const auto PreviousMode = Source->GetEditCompileMode();
				Source->SetEditCompileMode(EMaterialEditCompileMode::Manual);
				const auto Result = Source->ApplyMaterialGraph(*Working);
				if (!Result)
				{
					Source->SetEditCompileMode(PreviousMode);
					Error = Result.Diagnostics.empty() ? "The material changes could not be applied to the source."
						: Result.Diagnostics.front().Message;
					return false;
				}
				if (Source->HasUnsubmittedEdits()) Source->CompileEdits();
				Source->SetEditCompileMode(PreviousMode);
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
		DraftChanges.RecordApplied(Draft);
		if (Working->GetGraphChanges().GetEditRevision() == Draft.Revision) WorkingPackage->ClearDirty();
		return true;
	}
}
