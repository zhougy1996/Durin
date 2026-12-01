#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "AssetImportTask.gen.h"

namespace Durin
{
	class DFactory;
	class IAsyncAssetImportResult;
	class FImportResult;
	class FObjectReferencePurgeRegistration;
	struct FAssetImportTaskAccess;

	// Owner-thread inputs and managed outputs for one source file. Ordinary factories
	// complete synchronously even when bAsync is requested.
	DCLASS()
	class DAssetImportTask : public DObject
	{
		GENERATED_BODY()
	public:
		DURINED_API explicit DAssetImportTask(const FObjectInitializer& Initializer);
		DPROPERTY(Transient)
		std::string Filename;
		DPROPERTY(Transient)
		std::string DestinationPath;
		DPROPERTY(Transient)
		std::string DestinationName;
		DPROPERTY(Transient)
		bool bReplaceExisting = false;
		DPROPERTY(Transient)
		bool bReplaceExistingSettings = false;
		DPROPERTY(Transient)
		bool bAutomated = false;
		DPROPERTY(Transient)
		bool bSave = false;
		DPROPERTY(Transient)
		bool bAsync = false;
		DPROPERTY(Transient)
		TObjectPtr<DFactory> Factory;
		DPROPERTY(Transient)
		TObjectPtr<DObject> Options;
		DPROPERTY(Transient)
		std::vector<std::string> ImportedObjectPaths;

		// Owner-thread, single completion callback for one run. Registering after completion
		// invokes it immediately. An empty callback detaches a pending observer.
		DURINED_API auto OnDone(std::function<void(const DAssetImportTask&)> Callback) -> void;
		// Null for ordinary factories and rejected submissions. Replaced on the next accepted run.
		auto GetImportResult() const -> std::shared_ptr<FImportResult> { return ImportResult; }
		DURINED_API auto GetObjects() const -> const std::vector<DObject*>&;
		DURINED_API auto IsAsyncImportComplete() const -> bool;
	private:
		friend struct FAssetImportTaskAccess;
		auto TrackResultOwnership() -> void;
		bool bRunning = false;
		bool bAdvancing = false;
		bool bHasCompleted = false;
		std::function<void(const DAssetImportTask&)> DoneCallback;
		std::function<void()> Completion;
		std::shared_ptr<IAsyncAssetImportResult> AsyncResult;
		std::shared_ptr<FImportResult> ImportResult;
		std::shared_ptr<FObjectReferencePurgeRegistration> TaskRetirement;
		DPROPERTY(Transient)
		std::vector<TObjectPtr<DObject>> Results;
		mutable std::vector<DObject*> ObjectView;
	};
}
