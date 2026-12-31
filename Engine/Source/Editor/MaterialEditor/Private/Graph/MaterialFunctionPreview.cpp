#include "MaterialFunctionPreviewController.h"
#include "MaterialGraphEditInternals.h"
#include "MaterialEditingWorkingPackage.h"
#include "Widgets/MaterialPreview.h"

#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MaterialEditor
{
	struct FMaterialFunctionPreviewController::FRefresh
	{
		TWeakObjectPtr<DMaterialFunction> Working;
		TWeakObjectPtr<DMaterial> Preview;
		bool bRequested = true;

		auto RequestRefresh() -> void
		{
			bRequested = true;
			if (auto* Material = Preview.Get()) FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
		}

		void OnFunctionChanged(const DMaterialFunctionInterface& Changed)
		{
			if (bRequested) return;
			std::vector<DMaterialFunctionInterface*> Pending{Working.Get()};
			std::unordered_set<DMaterialFunctionInterface*> Visited;
			while (!Pending.empty())
			{
				auto* Function = Pending.back();
				Pending.pop_back();
				if (!IsValid(Function) || !Visited.insert(Function).second) continue;
				if (Function == &Changed || Visited.size() > MaterialFunctionMaxDependencies)
				{
					RequestRefresh();
					return;
				}
				for (const auto& Dependency : Function->GetFunctionDependencies()) Pending.push_back(Dependency.Get());
			}
		}
	};

	FMaterialFunctionPreviewController::~FMaterialFunctionPreviewController()
	{
		Retire();
		Material.Reset();
		if (PreviewPackage) MarkObjectHierarchyAsGarbage(PreviewPackage.Get());
	}

	auto FMaterialFunctionPreviewController::Initialize(DMaterialFunction& Function, std::string_view WindowId)
		-> std::expected<void, std::string>
	{
		auto Package = CreateWorkingPackage(*Function.GetPackage(), "__FunctionPreview");
		if (!Package) return std::unexpected(std::move(Package.error()));
		PreviewPackage = std::move(*Package);
		Material.Reset(NewObject<DMaterial>(DMaterial::StaticClass(), PreviewPackage.Get(), "Preview", EObjectFlags::Transient));
		Viewport = std::make_shared<FMaterialPreview>(WindowId);
		State = std::make_shared<FRefresh>();
		State->Working = &Function;
		State->Preview = Material.Get();
		FunctionChanged = GetMaterialFunctionChangedEvent().AddSP(State, &FRefresh::OnFunctionChanged);
		ReconcileOutput(Function.GetFunctionSignature());
		return {};
	}

	auto FMaterialFunctionPreviewController::SelectOutput(const FGuid& Id) -> bool
	{
		const auto* Function = State ? State->Working.Get() : nullptr;
		if (!Function || !std::ranges::contains(Function->GetFunctionSignature().Outputs, Id, &FMaterialFunctionPort::Id)) return false;
		if (Output != Id)
		{
			Output = Id;
			RequestRefresh();
		}
		return true;
	}

	auto FMaterialFunctionPreviewController::ReconcileOutput(const FMaterialFunctionSignature& Signature) -> void
	{
		if (std::ranges::contains(Signature.Outputs, Output, &FMaterialFunctionPort::Id)) return;
		const auto First = std::ranges::min_element(Signature.Outputs, {}, &FMaterialFunctionPort::DisplayOrder);
		const FGuid Fallback = First == Signature.Outputs.end() ? FGuid{} : First->Id;
		if (Fallback == Output) return;
		Output = Fallback;
		Configuration.reset();
	}

	auto FMaterialFunctionPreviewController::RequestRefresh() -> void
	{
		if (!State) return;
		Configuration.reset();
		State->RequestRefresh();
	}

	auto FMaterialFunctionPreviewController::Refresh() -> void
	{
		if (!State || !std::exchange(State->bRequested, false)) return;
		const TStrongObjectPtr<DMaterialFunction> Function(State->Working.Get());
		if (!Function) return;
		ReconcileOutput(Function->GetFunctionSignature());
		if (!Output.IsValid()) return;
		const auto Selected = Output;
		auto Result = Material->SetFunctionPreview(*Function, Selected);
		if (!State || State->bRequested || Output != Selected) return;
		if (!Result)
		{
			Configuration = GraphEditInternals::RejectCommand(std::move(Result.error()));
			return;
		}
		Configuration.emplace();
		RequestMaterialRecompile(*Material);
	}

	auto FMaterialFunctionPreviewController::Retire() -> void
	{
		if (!State) return;
		GetMaterialFunctionChangedEvent().Remove(FunctionChanged);
		State.reset();
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
		Output = {};
		Configuration.reset();
		if (auto Retired = std::exchange(Viewport, {})) Retired->SetVisible(false);
	}

	auto FMaterialFunctionPreviewController::SetVisible(bool bVisible) -> void
	{
		if (Viewport) Viewport->SetVisible(bVisible && HasConfiguredOutput());
	}
}
