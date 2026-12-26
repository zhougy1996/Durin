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

	// Factories and adapters consume only the inputs of the accepted submission.
	DSTRUCT()
	struct FAssetImportInputs
	{
		GENERATED_BODY()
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
		bool bSave = false;
		DPROPERTY(Transient)
		bool bAsync = false;
		DPROPERTY(Transient)
		TObjectPtr<DFactory> Factory;
		DPROPERTY(Transient)
		TObjectPtr<DObject> Options;
	};

	// Owner-thread inputs and managed outputs for one source file. Ordinary factories
	// complete synchronously even when bAsync is requested.
	DCLASS()
	class DAssetImportTask : public DObject
	{
		GENERATED_BODY()
	public:
		DURINED_API explicit DAssetImportTask(const FObjectInitializer& Initializer);
		DPROPERTY(Transient)
		FAssetImportInputs Inputs;
		DPROPERTY(Transient)
		std::vector<std::string> ImportedObjectPaths;

		// Null for ordinary factories and rejected submissions. Replaced on the next accepted run.
		auto GetImportResult() const -> std::shared_ptr<FImportResult> { return ImportResult; }
		DURINED_API auto GetObjects() const -> const std::vector<DObject*>&;
		DURINED_API auto IsAsyncImportComplete() const -> bool;
	private:
		friend struct FAssetImportTaskAccess;
		auto TrackResultOwnership() -> void;
		// Keep the running submission's object references visible to GC even if
		// callbacks edit Inputs for the next submission.
		DPROPERTY(Transient)
		FAssetImportInputs ActiveInputs;
		bool bRunning = false;
		bool bAdvancing = false;
		std::function<void()> RetireSubmission;
		std::shared_ptr<IAsyncAssetImportResult> AsyncResult;
		std::shared_ptr<FImportResult> ImportResult;
		std::shared_ptr<FObjectReferencePurgeRegistration> TaskRetirement;
		DPROPERTY(Transient)
		std::vector<TObjectPtr<DObject>> Results;
		mutable std::vector<DObject*> ObjectView;
	};
}
