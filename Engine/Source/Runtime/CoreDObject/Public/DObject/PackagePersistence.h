#pragma once

#include "CoreMinimal.h"
#include "DObject/PackageCapture.h"
#include "Misc/PackageWriter.h"
#include "Threading/Task.h"

namespace Durin
{
	namespace PackageSaveErrors
	{
		inline constexpr UnifiedError::FErrorId InvalidPath{"PackageSave", "InvalidPath"};
		inline constexpr UnifiedError::FErrorId InvalidPackageType{"PackageSave", "InvalidPackageType"};
		inline constexpr UnifiedError::FErrorId IoError{"PackageSave", "IoError"};
		inline constexpr UnifiedError::FErrorId StaleData{"PackageSave", "StaleData"};
		inline constexpr UnifiedError::FErrorId Busy{"PackageSave", "Busy"};
		inline constexpr UnifiedError::FErrorId ShuttingDown{"PackageSave", "ShuttingDown"};
	}

	namespace PackageSavePrivate
	{
		// Internal detached-work owner shared by file-only and Engine adapters.
		COREDOBJECT_API auto CheckAsyncAdmission(uint64 Bytes = 0) -> FSavePackageResult;
		struct FAsyncSaveState;
		using FAsyncSavePublicationFactory = std::function<Tasks::FTask(const Tasks::FTask&,
			const std::shared_ptr<FAsyncSaveState>&)>;
		COREDOBJECT_API auto SubmitAsyncSaveTask(uint64 Bytes, std::function<void()> Write,
			FAsyncSavePublicationFactory MakePublication, std::function<void()> Cleanup) -> FSavePackageResult;
		COREDOBJECT_API auto BeginAsyncSavePublication(const std::shared_ptr<FAsyncSaveState>& Save) -> void;
		COREDOBJECT_API auto EndAsyncSavePublication() -> void;
		// The factory binds synchronously. The accepted publication owns the callback
		// until it runs on GameThread, where its captures retire inside the publication scope.
		template<typename TResult, typename F>
		auto SubmitTypedAsyncSave(Tasks::TTask<TResult>& Task, uint64 Bytes, std::function<void()> Write, F&& Publish)
			-> FSavePackageResult
		{
			return SubmitAsyncSaveTask(Bytes, std::move(Write),
				[&](const Tasks::FTask& Disk, const std::shared_ptr<FAsyncSaveState>& Save) {
					Task = Tasks::Launch("Package.SavePublication",
						[Save, Publish = std::forward<F>(Publish)]() mutable -> TResult {
							BeginAsyncSavePublication(Save);
							struct FScope { ~FScope() { EndAsyncSavePublication(); } } Scope;
							auto Invoke = std::move(Publish);
							return std::invoke(Invoke);
						}, Disk, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
					return Tasks::FTask(Task);
				}, {});
		}
		COREDOBJECT_API auto PollAsyncSaves() -> void;
		COREDOBJECT_API auto SetAsyncSaveAdmission(bool bAccepting) -> void;
		enum class EPublicationFault : uint8 { None, RejectAdmission };
		COREDOBJECT_API auto SetAsyncSavePublicationFaultForTests(EPublicationFault Fault) -> void;
		COREDOBJECT_API auto SetAsyncSaveLimitsForTests(uint32 MaxOperations, uint64 MaxBytes) -> void;
	}
	// Complete captures all selected values. Delta uses the paired defaults.
	enum class EPackageSaveMode : uint8 { Delta, Complete };
	struct FPackageSaveOptions
	{
		// Explicit physical destination; an empty path uses the configured resolver.
		std::filesystem::path Destination;
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		FPackageCaptureOptions Capture;
		bool bKeepDirty = false;
	};
	// GameThread callbacks for a staged save with an application-owned package codec.
	struct FStagedPackageSavePolicy
	{
		std::function<FSavePackageResult(FByteBuffer&, FByteBuffer&, std::vector<FObjectKey>&)> Encode;
		std::function<void()> OnSubmitted;
		std::function<FSavePackageResult()> BeforeCommit;
	};
	struct FStagedPackageSaveResult
	{
		FSavePackageResult Write;
		FFilePublicationStamp Stamp;
	};
	namespace PackageSavePrivate
	{
		// Commit and verify the destination while rollback is still possible.
		COREDOBJECT_API auto CommitAndInspect(IPackageWriteOperation& Write, const std::filesystem::path& Destination)
			-> FStagedPackageSaveResult;
		struct FStagedSaveWork
		{
			uint64 Bytes;
			std::function<void()> Stage;
			std::function<FStagedPackageSaveResult()> Complete;
		};
	}
	struct FSavePackageContext
	{
		FPackageSaveOptions Options;
		std::shared_ptr<IPackageWriter> Writer = GetFilePackageWriter();
		COREDOBJECT_API auto SaveAsync(DPackage* Package) const
			-> Tasks::TTask<FSavePackageResult>;
		// Accepted saves publish inside the tracked GameThread completion. Rejections publish inline.
		template<typename F>
		auto SaveAsync(DPackage* Package, FStagedPackageSavePolicy Policy, F Publish) const
			-> Tasks::TTask<std::invoke_result_t<F&, FStagedPackageSaveResult>>
		{
			return SaveStagedAsync(Package, std::move(Policy), true, std::move(Publish));
		}
		auto Capture(DPackage* Package, ObjectPackage::FLinkerTables& OutLinker,
			uint32 FormatVersion = ObjectPackage::DastV12FormatVersion, std::vector<FObjectKey>* OutExports = nullptr) const
			-> std::expected<void, FPackageCaptureError>
		{
			return CapturePackageLinker(Package, Options.Mode == EPackageSaveMode::Complete
				? EDefaultDeltaMode::NoDelta : EDefaultDeltaMode::Enabled, Options.Capture, OutLinker, FormatVersion, OutExports);
		}
		// Detached callers supply file order and recovery paths; ownership transfers.
		auto BeginWrite(std::vector<FPackageWriteFile> Files) const
			-> std::unique_ptr<IPackageWriteOperation>
		{ return (Writer ? Writer : GetFilePackageWriter())->Begin(std::move(Files)); }
	private:
		template<typename F>
		auto SaveStagedAsync(DPackage* Package, FStagedPackageSavePolicy Policy, bool bVerifyFile, F Publish) const
			-> Tasks::TTask<std::invoke_result_t<F&, FStagedPackageSaveResult>>
		{
			using TResult = std::invoke_result_t<F&, FStagedPackageSaveResult>;
			auto OnSubmitted = std::move(Policy.OnSubmitted);
			PackageSavePrivate::FStagedSaveWork Work;
			auto Prepared = PrepareStagedSave(Package, std::move(Policy), bVerifyFile, Work);
			if (!Prepared) return Tasks::MakeCompletedTask(Publish({.Write = std::move(Prepared)}));
			Tasks::TTask<TResult> Task;
			auto Submitted = PackageSavePrivate::SubmitTypedAsyncSave(Task, Work.Bytes, std::move(Work.Stage),
				[Complete = std::move(Work.Complete), Publish]() mutable { return Publish(Complete()); });
			if (!Submitted) return Tasks::MakeCompletedTask(Publish({.Write = std::move(Submitted)}));
			if (OnSubmitted) OnSubmitted();
			return Task;
		}
		COREDOBJECT_API auto PrepareStagedSave(DPackage* Package, FStagedPackageSavePolicy Policy, bool bVerifyFile,
			PackageSavePrivate::FStagedSaveWork& Work) const -> FSavePackageResult;
	};
	using FPackageDestinationResolver = std::function<std::filesystem::path(const DPackage&)>;
	COREDOBJECT_API auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void;

}
