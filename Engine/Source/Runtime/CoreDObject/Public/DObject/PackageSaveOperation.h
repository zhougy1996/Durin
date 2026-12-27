#pragma once

#include "CoreMinimal.h"
#include "DObject/PackagePersistence.h"
#include "DObject/StrongObjectPtr.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// One captured snapshot. Only Stage may run off the game thread.
	class FPackageSaveOperation
	{
	public:
		COREDOBJECT_API ~FPackageSaveOperation();
		COREDOBJECT_API auto Prepare(DPackage* InPackage, FSavePackageContext InContext,
			ObjectPackage::FPackageMetadata* Registry = nullptr) -> FSavePackageResult;
		COREDOBJECT_API auto Stage() -> void;
		COREDOBJECT_API auto Complete(FFilePublicationStamp* Stamp = nullptr) -> FSavePackageResult;
		// The same tracked GameThread task runs the entire completion, including
		// any higher-level work that consumes the committed snapshot.
		// For a batch, return the disk event for WaitAny, or the blocking
		// completion with an invalid result task on temporary pressure.
		template<typename T>
		static auto Launch(const std::shared_ptr<T>& Operation, Tasks::FTask* DiskOrBlocker = nullptr) -> Tasks::TTask<FSavePackageResult>
		{
			auto Disk = QueueStage(Operation, DiskOrBlocker);
			if (!Disk)
			{
				if (DiskOrBlocker && DiskOrBlocker->IsValid()) return {};
				return Tasks::MakeCompletedTask(std::move(Disk.error()));
			}
			if (DiskOrBlocker) *DiskOrBlocker = *Disk;
			auto Task = Tasks::Launch("Package.EndSave", [Operation] { return Operation->Complete(); },
				*Disk, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			Operation->OnSubmitted(std::move(*Disk), Task);
			return Task;
		}

	protected:
		TStrongObjectPtr<DPackage> Package;
		FSavePackageContext Context;
		FSavePackageResult StageResult;

	private:
		COREDOBJECT_API static auto QueueStage(std::shared_ptr<FPackageSaveOperation> Operation, Tasks::FTask* Blocker)
			-> std::expected<Tasks::FTask, FSavePackageResult>;
		COREDOBJECT_API auto OnSubmitted(Tasks::FTask Disk, Tasks::FTask Completion) -> void;
		auto ProtectCapturedEdits() -> void;
		auto NotifySaved() -> void;
		auto Commit(FFilePublicationStamp* Stamp) -> FSavePackageResult;
		std::vector<TStrongObjectPtr<DObject>> Exports;
		std::vector<FObjectKey> DiskExports;
		FXxHash128 MainDigest{};
		FPackagePath Identity;
		uint64 DetachedBytes = 0;
		std::unique_ptr<IPackageWriteOperation> Write;
		bool bRetiringPrevious = false;
		bool bCommitted = false;
		bool bAuthoredSave = true;
		bool bRestoreDirtyOnFailure = false;
	};
}
