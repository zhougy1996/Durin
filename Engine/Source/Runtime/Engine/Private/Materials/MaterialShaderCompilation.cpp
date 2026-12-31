#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "MaterialIRBuilder.h"
#include "MaterialShaderMapInputs.h"
#include "MaterialShaderMapLayout.h"

namespace Durin
{
	void FShaderCompilingManager::FailMaterialTranslation(uint64 Id, std::vector<FMaterialProgramDiagnostic> Diagnostics)
	{
		std::lock_guard Lock(CompileQueueMutex);
		auto& Batch = ShaderMapJobs.at(Id);
		std::get<FMaterialJobs>(Batch.Owner).Jobs.clear();
		Batch.Diagnostics = std::move(Diagnostics);
		Batch.NumPendingJobs = 0;
		RetireIfCompleteLocked(Id);
	}

	void FShaderCompilingManager::StartMaterialCompilation(uint64 Id, FMaterialJobs& Material,
		const DMaterial& Source, FMaterialShaderMapInputs&& Inputs)
	{
		try
		{
			auto Graph = BuildMaterialGraph(Source, Inputs);
			if (!Graph.Diagnostics.empty()) return FailMaterialTranslation(Id, std::move(Graph.Diagnostics));

			// A translating batch cannot retire until it reports jobs or diagnostics.
			auto Translate = [this, Id, &Material, Graph = std::move(Graph),
				Inputs = std::move(Inputs)]() mutable {
				try
				{
					auto Jobs = TranslateMaterialJobs(Id, Material, Graph, std::move(Inputs));
					if (!Jobs) return FailMaterialTranslation(Id, {{.Message = std::move(Jobs.error())}});
					if (Jobs->empty()) return FailMaterialTranslation(Id, {{.Message = "Empty material shader job set."}});
					SubmitMaterialJobs(Id, std::move(*Jobs));
				}
				catch (...) { FailMaterialTranslation(Id, {{.Message = "Material translation failed."}}); }
			};
			if (IsTaskSchedulerRunning()) Tasks::Launch("TranslateMaterial", std::move(Translate));
			else Translate();
		}
		catch (...) { FailMaterialTranslation(Id, {{.Message = "Material graph preparation failed."}}); }
	}
}
#endif
