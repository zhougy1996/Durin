#include "MaterialFunctionPreviewController.h"
#include "MaterialGraphEditInternals.h"
#include "MaterialEditingWorkingPackage.h"
#include "Widgets/MaterialPreview.h"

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
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		Viewport = std::make_shared<FMaterialPreview>(WindowId);
		Working = &Function;
		Invalidation.SetFunction(&Function, Material.Get());
		ReconcileOutput(Function.GetFunctionSignature());
		return {};
	}

	auto FMaterialFunctionPreviewController::SelectOutput(const FGuid& Id) -> bool
	{
		const auto* Function = Working.Get();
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
		RequestRefresh();
	}

	auto FMaterialFunctionPreviewController::RequestRefresh() -> void
	{
		if (!Working.IsValid()) return;
		Configuration.reset();
		Invalidation.RequestRefresh();
	}

	auto FMaterialFunctionPreviewController::Refresh() -> void
	{
		const TStrongObjectPtr<DMaterialFunction> Function(Working.Get());
		if (!Function) return;
		ReconcileOutput(Function->GetFunctionSignature());
		const bool bRefresh = Invalidation.ConsumeRefreshRequest();
		if (!Output.IsValid()) return;
		if (bRefresh)
		{
			const auto Selected = Output;
			auto Result = BuildMaterialFunctionPreview(*Function, Selected, *Material);
			if (Working.Get() != Function.Get() || Output != Selected) return;
			Configuration = std::move(Result);
			if (HasConfiguredOutput()) Material->CompileEdits();
		}
		else if (HasConfiguredOutput() && Material->GetMaterialCompileStatus().HasUnsubmittedEdits())
			Material->CompileEdits();
	}

	auto FMaterialFunctionPreviewController::Retire() -> void
	{
		Invalidation.SetFunction(nullptr);
		Working.Reset();
		Output = {};
		Configuration.reset();
		if (auto Retired = std::exchange(Viewport, {})) Retired->SetVisible(false);
	}

	auto FMaterialFunctionPreviewController::SetVisible(bool bVisible) -> void
	{
		if (Viewport) Viewport->SetVisible(bVisible && HasConfiguredOutput());
	}

	auto FMaterialFunctionPreviewController::Draw() -> void
	{
		const auto ActiveViewport = Viewport;
		if (ActiveViewport && HasConfiguredOutput()) ActiveViewport->Draw(Material.Get());
	}

	auto FMaterialFunctionPreviewController::GetCompileDiagnostics() const -> std::span<const FMaterialProgramDiagnostic>
	{
		return HasConfiguredOutput() ? Material->GetMaterialCompileDiagnostics() : std::span<const FMaterialProgramDiagnostic>{};
	}
}
