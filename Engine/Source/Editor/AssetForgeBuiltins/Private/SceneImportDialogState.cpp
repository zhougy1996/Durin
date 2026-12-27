#include "AssetForge/Builtins/SceneImportDialogState.h"

#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Package.h"
#include "AssetTools/IAssetTools.h"
#include "DObject/DObjectGlobals.h"
#include "Import/ImportDialogSupport.h"

namespace Durin::AssetForge::Builtins
{
	FSceneImportDialogState::~FSceneImportDialogState() { ResetSession(); }

	auto FSceneImportDialogState::TryOpen() -> bool
	{
		if (Execution && (!Execution->IsDone() || bCompletionPending)) return false;
		if (Session && Session->GetProgress().Phase != EAssetImportPhase::Ready
			&& !Session->IsDone()) return false;
		ResetSession();
		MaterialOptions = {};
		OutputPreview = {};
		return true;
	}

	auto FSceneImportDialogState::ResetSession() -> void
	{
		if (Execution) Execution->OnDone({});
		bCompletionPending = false;
		bPreviewDirty = true;
		Session.reset();
		Execution.reset();
	}

	auto FSceneImportDialogState::Tick() -> FAssetImportStatus*
	{
		if (Session && !Session->IsDone())
		{
			Session->Tick();
			if (Session->IsDone()) bCompletionPending = true;
		}
		return Execution ? Execution.get() : static_cast<FAssetImportStatus*>(Session.get());
	}

	auto FSceneImportDialogState::Submit(const FPackagePath& Directory, const FImportDialogCallbacks& Callbacks) -> void
	{
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		if (!Session || !Session->ConfigureTask(*Task, Directory, MaterialOptions)) return;
		auto Submission = IAssetTools::Get().ImportAssetAsync(*Task);
		if (!Submission)
		{
			Callbacks.Report(Submission.error());
			return;
		}
		Execution = std::move(*Submission);
		Session.reset();
		Execution->OnDone([this](const FImportResult&) { bCompletionPending = true; });
	}
}
