#include "Widgets/MaterialEditingSession.h"
#include "Graph/MaterialGraphCanvas.h"
#include "MaterialEditingWorkingPackage.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"

#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "DObject/Package.h"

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
		Source = &InSource;
		SourceRevision = ReadSourceRevision(*Source);
		auto Package = CreateWorkingPackage(*InSource.GetPackage(), "__MaterialEditorPreview");
		if (!Package) { Error = std::move(Package.error()); return false; }
		WorkingPackage = std::move(*Package);
		const auto Copy = InSource.DuplicateForEditing(*WorkingPackage);
		if (!Copy) { Error = Copy.error(); return false; }
		Working = *Copy;
		Working->SetEditCompileMode(Mode);
		Graph = DMaterialGraph::Create(*Working);
		PublishedWorkingRevision = Working->GetGraphChanges().GetEditRevision();
		WorkingPackage->ClearDirty();
		// Transient objects skip normal package dirtying. Replay restores the recorded dirty bit itself.
		WorkingChangeHandle = Working->GetGraphChanges().Subscribe(*Working, [this](const FMaterialGraphChangeSet&) {
			if (!GIsTransacting && Working->GetGraphChanges().GetEditRevision() != PublishedWorkingRevision)
				WorkingPackage->MarkDirty();
		});
		Working->CompileEdits();

		return true;
	}

	auto FMaterialEditingSession::HasUnappliedChanges() const -> bool
	{
		if (!Working || !WorkingPackage) return false;
		if (WorkingPackage->IsDirty()) return true;
		if (!Source) return false;
		if (ReadSourceRevision(*Source) != SourceRevision)
			return Working->GetGraphChanges().GetEditRevision() != PublishedWorkingRevision;
		return Source->GetRootPosition() != Working->GetRootPosition()
			|| Source->GetMaterialGraphPresentation() != Working->GetMaterialGraphPresentation()
			|| HasSemanticChanges();
	}

	auto FMaterialEditingSession::GetReloadableDraftRevision() const -> std::optional<uint64>
	{
		if (!Working || bPublishing || HasUnappliedChanges()) return std::nullopt;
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

	auto FMaterialEditingSession::HasSemanticChanges() const -> bool
	{
		return Source->GetDomain() != Working->GetDomain()
			|| Source->GetStaticProperties() != Working->GetStaticProperties()
			|| CaptureMaterialOutputBindings(*Source) != CaptureMaterialOutputBindings(*Working)
			|| !std::ranges::equal(Source->GetExpressionCollection().Expressions, Working->GetExpressionCollection().Expressions,
				[](const auto& Original, const auto& Draft) {
					return Original && Draft && HaveSameMaterialExpressionFields(*Original, *Draft);
				});
	}

	auto FMaterialEditingSession::CheckSource(std::string& Error) const -> bool
	{
		if (bPublishing)
		{
			Error = "Material publication is in progress.";
			return false;
		}
		if (!Source || !Working || !Source->GetPackage())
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
		if (!CheckSource(Error)) return false;
		if (!HasUnappliedChanges()) return true;
		if (!HasSemanticChanges()) return ApplyCurrent(Error);
		const auto Status = Working->GetMaterialCompileStatus();
		if (Status.HasUnsubmittedEdits() || (!Status.IsCurrent() && Working->IsCompilationFinished()))
			Working->CompileEdits();
		FAssetCompilingManager::Get().FinishCompilationForObject(*Working);
		return ApplyCurrent(Error);
	}

	auto FMaterialEditingSession::ApplyCurrent(std::string& Error) -> bool
	{
		if (!CheckSource(Error)) return false;
		if (!HasUnappliedChanges()) return true;
		const bool bSemantic = HasSemanticChanges();
		if (bSemantic)
		{
			if (!Working->GetMaterialCompileStatus().IsCurrent())
			{
				Error = "Apply requires a successful compilation of the current preview. Compile the latest edits and retry.";
				return false;
			}
		}
		const auto [X, Y] = Working->GetRootPosition();
		const auto WorkingRevision = Working->GetGraphChanges().GetEditRevision();
		struct FPublishScope
		{
			bool& Flag;
			explicit FPublishScope(bool& InFlag) : Flag(InFlag) { Flag = true; }
			~FPublishScope() { Flag = false; }
		} Publishing(bPublishing);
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
				if (Source->GetMaterialCompileStatus().HasUnsubmittedEdits()) Source->CompileEdits();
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
		if (Working->GetGraphChanges().GetEditRevision() == WorkingRevision)
		{
			PublishedWorkingRevision = WorkingRevision;
			WorkingPackage->ClearDirty();
		}
		return true;
	}
}
