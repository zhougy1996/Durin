#pragma once

#include "CoreMinimal.h"

#include "Misc/FeedbackContext.h"
#include "Misc/SavePackageResult.h"
#include "Tasks/Task.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "DObject/StrongObjectPtr.h"
#include "Import/ImportDialogSupport.h"

namespace Durin::TextureEditor
{
	// Failed imports that produced assets use ordinary package recovery.
	class FTextureFileImport
	{
	public:
		explicit FTextureFileImport(FImportDialogCallbacks InCallbacks = {})
			: Callbacks(std::move(InCallbacks)) {}
		~FTextureFileImport();
		auto SetCallbacks(FImportDialogCallbacks Next) -> bool
		{ if (IsRunning()) return false; Callbacks = std::move(Next); return true; }
		// One bounded batch at a time. Tick is called by the editor host, including
		// when the browser is hidden. Only detached capture/decode runs on our worker.
		auto Begin(std::vector<std::string> Files, std::string Directory) -> bool;
		auto Tick(bool bAllowMutation = true) -> void;
		// Before commit, discard captured input. After commit, finish save and skip queued files.
		auto Cancel() -> void { bCancelRequested = true; }
		auto IsRunning() const -> bool { return bRunning; }
		auto GetCompletedCount() const -> size_t { return Next; }
		auto GetTotalCount() const -> size_t { return Files.size(); }
		auto GetSavedCount() const -> size_t { return SavedCount; }
		auto GetFailedCount() const -> size_t { return Errors.size(); }
		auto GetCanceledCount() const -> size_t { return bRunning ? 0 : Files.size() - Next; }
		auto GetErrors() const -> const std::vector<std::string>& { return Errors; }
		auto GetActivity() const -> std::string;
		auto GetTimingDetails() const -> const std::string& { return TimingDetails; }
		auto ImportFile(std::string_view Filename, std::string_view Directory)
			-> DObject*;

	private:
		auto AdmitFile(std::string_view Filename, std::string_view Directory,
			std::shared_ptr<const AssetForge::Builtins::FPreparedTexture2DImport> Prepared = {}, FFeedbackContext* Warn = nullptr) -> DObject*;
		auto FinishBatch() -> void;
		FImportDialogCallbacks Callbacks;
		struct FPreparation
		{
			std::shared_ptr<AssetForge::Builtins::FPreparedTexture2DImport> Data;
			std::string Message;
			double PreparationMilliseconds = 0;
		};
		static auto PrepareFile(const std::string& Filename) -> FPreparation;
		std::future<FPreparation> Preparation;
		TStrongObjectPtr<DTexture2D> Active;
		Tasks::TTask<FSavePackageResult> DiskSave;
		std::chrono::steady_clock::time_point SaveStarted;
		std::vector<std::string> Files;
		std::string Directory;
		std::vector<std::string> Published;
		std::vector<std::string> Errors;
		std::string TimingDetails;
		double PreparationMilliseconds = 0;
		std::chrono::steady_clock::time_point CompilationStart;
		size_t Next = 0, SavedCount = 0;
		bool bRunning = false, bCancelRequested = false, bMutationAllowed = true;
	};
}
