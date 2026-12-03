#include "MaterialFunctionPreview.h"
#include "MaterialGraphEditInternals.h"

#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionValidation.h"

namespace Durin::MaterialEditor
{
	struct FMaterialFunctionPreviewInvalidation::FState
	{
		TWeakObjectPtr<DMaterialFunctionInterface> Function;
		TWeakObjectPtr<DMaterial> Preview;
		bool bRequested = true;

		auto RequestRefresh() -> void
		{
			bRequested = true;
			if (auto* Material = Preview.Get()) FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
		}
	};

	FMaterialFunctionPreviewInvalidation::FMaterialFunctionPreviewInvalidation()
		: State(std::make_shared<FState>())
	{
		Handle = GetMaterialFunctionChangedEvent().AddLambda(
			[Weak = std::weak_ptr<FState>(State)](const DMaterialFunctionInterface& Changed) {
				const auto Current = Weak.lock();
				if (!Current || Current->bRequested) return;
				std::vector<DMaterialFunctionInterface*> Pending{Current->Function.Get()};
				std::unordered_set<DMaterialFunctionInterface*> Visited;
				while (!Pending.empty())
				{
					auto* Function = Pending.back();
					Pending.pop_back();
					if (!IsValid(Function) || !Visited.insert(Function).second) continue;
					// Conservative recovery for malformed excessive dependency closures.
					if (Function == &Changed || Visited.size() > MaterialFunctionMaxDependencies)
					{
						Current->RequestRefresh();
						return;
					}
					for (const auto& Dependency : Function->GetFunctionDependencies()) Pending.push_back(Dependency.Get());
				}
			});
	}

	FMaterialFunctionPreviewInvalidation::~FMaterialFunctionPreviewInvalidation()
	{
		GetMaterialFunctionChangedEvent().Remove(Handle);
	}

	auto FMaterialFunctionPreviewInvalidation::SetFunction(DMaterialFunctionInterface* Function, DMaterial* Preview) -> void
	{
		if (State->Function.Get() == Function && State->Preview.Get() == Preview) return;
		RequestRefresh();
		State->Function = Function;
		State->Preview = Preview;
	}

	auto FMaterialFunctionPreviewInvalidation::RequestRefresh() -> void { State->RequestRefresh(); }
	auto FMaterialFunctionPreviewInvalidation::ConsumeRefreshRequest() -> bool
	{
		return std::exchange(State->bRequested, false);
	}

	auto BuildMaterialFunctionPreview(DMaterialFunctionInterface& Function,
		const FGuid& OutputId, DMaterial& Preview) -> FMaterialGraphCommandResult
	{
		using namespace GraphEditInternals;
		auto* Working = Cast<DMaterialFunction>(&Function);
		if (!Working) return RejectCommand("The preview function has no editable expression graph.");
		std::vector<FMaterialFunctionOwnerStamp> Closure;
		const std::array<DMaterialFunctionInterface*, 1> Roots{Working};
		auto Validation = ValidateMaterialFunctionDependencies(Roots, Closure);
		if (!Validation) return RejectCommand("The function cannot be previewed.", std::move(Validation.Diagnostics));
		if (const auto Configured = Preview.SetFunctionPreview(*Working, OutputId); !Configured)
			return RejectCommand(Configured.error());
		return {};
	}
}
