#include "DObject/ObjectLifecycle.h"
#include "Texture/Texture2D.h"
#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"
#include "Import/TextureFileImport.h"
#include "PackageTools.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"

#include "AssetTools/IAssetTools.h"
#include "FileHelpers.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "Asset/AssetCompilingManager.h"

namespace Durin::TextureEditor
{
	auto FTextureFileImport::ImportFile(std::string_view Filename, std::string_view TargetDirectory) -> DObject*
	{
		if (bRunning) { Callbacks.Report("A texture import is already running."); return nullptr; }
		FFeedbackContext Feedback({}, [this](ELogLevel, std::string_view Message) { Callbacks.Report(std::string(Message)); });
		FScopedFeedbackContext Scope(Feedback);
		if (TargetDirectory.empty()) { Feedback.Error("Choose a destination folder in the Content Browser."); return nullptr; }
		auto Imported = AdmitFile(PrepareFile(Filename), TargetDirectory);
		if (!Imported) return nullptr;
		FAssetCompilingManager::Get().FinishCompilationForObject(*Imported);
		const auto Result = DEditorLoadingAndSavingUtils::SavePackage(Imported->GetPackage());
		if (Result) Callbacks.NotifyAssetCreated(Imported->GetPackage()->GetPackagePath());
		else Callbacks.Report(std::format("Imported {}. {}{}",
			Imported->GetPackage()->GetPackagePath(), Result.State != EPackageWriteState::NotCommitted
				? "" : "Package save failed. Use File > Save All Packages. ", Result.Error->ToString()));
		return Imported.Get();
	}

	auto FTextureFileImport::AdmitFile(const FPreparation& Prepared, std::string_view Directory) -> TStrongObjectPtr<DTexture2D>
	{
		Callbacks.Clear();
		if (!Prepared.Data)
		{
			FFeedbackContext::Get().Error(Prepared.Message);
			return nullptr;
		}
		const auto& Filename = Prepared.Data->Filename;
		std::string Prefix(Directory);
		if (!Prefix.ends_with('/')) Prefix.push_back('/');
		std::string Name = std::filesystem::path(Filename).stem().generic_string();
		if (Name.empty()) Name = "Texture";
		std::string PackageName, AssetName;
		IAssetTools::Get().CreateUniqueAssetName(Prefix + Name, {}, PackageName, AssetName);
		if (PackageName.empty() || AssetName.empty()) return nullptr;
		FPackagePath Destination;
		if (!FPackagePath::TryCreate(PackageName, Destination))
		{
			FFeedbackContext::Get().Error("The texture destination is invalid.");
			return nullptr;
		}
		auto* Factory = NewObject<AssetForge::Builtins::DTexture2DFactory>(
			GetTransientPackage(), NAME_None, EObjectFlags::Transient);
		Factory->SetImportSettings({.Usage = Prepared.Usage});
		Factory->SetPreparedImport(Prepared.Data);
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		Task->Inputs = {.Filename = Filename, .DestinationPath = PackageName.substr(0, PackageName.find_last_of('/')),
			.DestinationName = AssetName, .Factory = Factory};
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		const auto& Objects = Task->GetObjects();
		TStrongObjectPtr<DTexture2D> Imported(Objects.empty() ? nullptr : Cast<DTexture2D>(Objects.front()));
		MarkAsGarbage(Task.Get()); Task.Reset();
		return Imported;
	}

	FTextureFileImport::~FTextureFileImport()
	{
		// Join feature-owned decoding. Engine owns admitted saves independently of this observer.
		if (Preparation.valid()) Preparation.wait();
		DiskSave = {};
		if (Active)
		{
			// The authored import is already committed. Preserve it, including any
			// external edits, and drain current compilation before releasing ownership.
			FAssetCompilingManager::Get().FinishCompilationForObject(*Active);
			Active.Reset();
		}
	}

	auto FTextureFileImport::Begin(std::vector<std::string> InFiles, std::string InDirectory) -> bool
	{
		if (bRunning || InFiles.empty() || InDirectory.empty()) return false;
		Files.clear();
		for (auto& File : InFiles)
			if (!std::ranges::contains(Files, File)) Files.push_back(std::move(File));
		Directory = std::move(InDirectory);
		Next = SavedCount = 0;
		Published.clear(); Errors.clear();
		TimingDetails.clear();
		bCancelRequested = false;
		bRunning = true;
		return true;
	}

	auto FTextureFileImport::GetActivity() const -> std::string
	{
		if (!bRunning || Next >= Files.size()) return {};
		return std::format("{} {}/{}: {}", DiskSave.IsValid() ? "Saving" : Active ? "Building" : "Reading",
			Next + 1, Files.size(), std::filesystem::path(Files[Next]).filename().generic_string());
	}

	auto FTextureFileImport::FinishBatch() -> void
	{
		bRunning = false;
		if (Published.size() == 1) Callbacks.NotifyAssetCreated(Published.front());
		else if (!Published.empty()) Callbacks.NotifyImportedDirectory(Directory);
	}

	auto FTextureFileImport::Tick(bool bAllowMutation) -> void
	{
		if (!bRunning) return;
		if (bCancelRequested && !Active && !Preparation.valid()) return FinishBatch();
		if (!bAllowMutation && !(bCancelRequested && Preparation.valid())) return;
		auto Fail = [this](std::string Message) {
			Errors.push_back(std::format("{}: {}", Files[Next], Message));
			++Next;
		};
		if (Active)
		{
			if (!Active->IsAsyncCacheComplete()) return;
			const auto CompilationEnd = DiskSave.IsValid() ? SaveStarted : std::chrono::steady_clock::now();
			auto* Package = Active->GetPackage();

			FPackagePath Path;
			require(FPackagePath::TryCreate(Package->GetPackagePath(), Path));
			if (!DiskSave.IsValid())
			{
				SaveStarted = CompilationEnd;
				DiskSave = SavePackageAsync(Package);
			}
			if (!DiskSave.IsCompleted()) return;
			const auto Saved = DiskSave.GetResult();
			DiskSave = {};
			const auto Filename = Files[Next];
			double SaveMilliseconds = 0;
			const auto& Result = Saved;
			SaveMilliseconds = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - SaveStarted).count();
			if (Result) { Published.push_back(Path.ToString()); ++SavedCount; ++Next; }
			else Fail(std::format("Imported. {}{}",
				Result.State != EPackageWriteState::NotCommitted ? "" : "Package save failed. Use File > Save All Packages. ",
				Result.Error->ToString()));
			Active.Reset();
			if (Result && !Package->IsDirty()) DPackageTools::UnloadPackages(std::array{Package});
			TimingDetails += std::format(
				"{}: prepare {:.1f} ms, compilation elapsed {:.1f} ms, save {:.1f} ms\n",
				Filename, PreparationMilliseconds,
				std::chrono::duration<double, std::milli>(CompilationEnd - CompilationStart).count(),
				SaveMilliseconds);
			return;
		}
		if (Preparation.valid())
		{
			if (Preparation.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
			auto Prepared = Preparation.get();
			PreparationMilliseconds = Prepared.PreparationMilliseconds;
			if (bCancelRequested) { FinishBatch(); return; }
			CompilationStart = std::chrono::steady_clock::now();
			std::string Error;
			FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view Message) {
				if (Level >= ELogLevel::Error) Error += Message;
				else FFeedbackContext::Get().Serialize(Level, Message);
			});
			FScopedFeedbackContext Scope(Feedback);
			Active = AdmitFile(Prepared, Directory);
			if (!Active) Fail(Error);
			return;
		}
		if (bCancelRequested || Next == Files.size()) { FinishBatch(); return; }
		try
		{
			Preparation = std::async(std::launch::async, PrepareFile, Files[Next]);
		}
		catch (const std::exception& Error) { Fail(Error.what()); }
	}

	auto FTextureFileImport::PrepareFile(std::string_view Filename) -> FPreparation
	{
		FPreparation Result;
		const auto Start = std::chrono::steady_clock::now();
		try
		{
			auto Prepared = AssetForge::Builtins::PrepareTexture2DImport(Filename);
			if (!Prepared)
				Result.Message = Prepared.error();
			else
			{
				Result.Usage = Prepared->InferUsage();
				Result.Data = std::make_shared<AssetForge::Builtins::FPreparedTexture2DImport>(std::move(*Prepared));
			}
		}
		catch (const std::exception& Error) { Result.Data.reset(); Result.Message = Error.what(); }
		Result.PreparationMilliseconds = std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - Start).count();
		return Result;
	}

}
