#include "IRendererModule.h"
#include "Engine/World.h"
#include "SceneViewExtension.h"

#include "Rendering/PrimitiveDrawInterface.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		std::vector<std::weak_ptr<ISceneViewExtension>> RegisteredExtensions;

		auto SealForRenderQueue(FSceneViewFamily& Family) -> void
		{
			for (auto& View : Family.GetViews())
			{
				FViewPrimitiveDrawInterface(View).Seal();
				View.ResolvePostProcessMaterials_GameThread();
			}
		}
	}

	void FSceneViewExtensions::RegisterExtension(const FSceneViewExtensionRef& Extension)
	{
		CheckGameThread();
		require(Extension);
		std::erase_if(RegisteredExtensions, [](const auto& Entry) { return Entry.expired(); });
		for (const auto& Entry : RegisteredExtensions)
			if (Entry.lock() == Extension) return;
		RegisteredExtensions.emplace_back(Extension);
	}

	void FSceneViewExtensions::UnregisterExtension(const FSceneViewExtensionRef& Extension)
	{
		CheckGameThread();
		std::erase_if(RegisteredExtensions, [&](const auto& Entry) {
			const auto Owner = Entry.lock();
			return !Owner || Owner == Extension;
		});
	}

	void FSceneViewFamily::AddViewExtension(FSceneViewExtensionRef Extension)
	{
		require(Extension);
		if (std::ranges::find(ViewExtensions, Extension) == ViewExtensions.end())
			ViewExtensions.push_back(std::move(Extension));
	}

	void FSceneViewExtensions::SetupViewExtensions(FSceneViewFamily& Family, const FSceneViewport* Viewport)
	{
		CheckGameThread();
		// Finish traversing the registry before invoking plugin code. Changes affect the next submission.
		std::erase_if(RegisteredExtensions, [](const auto& Entry) { return Entry.expired(); });
		for (const auto& Entry : RegisteredExtensions)
			if (auto Extension = Entry.lock()) Family.AddViewExtension(std::move(Extension));

		if (Family.ViewExtensions.empty()) return;
		auto Active = std::move(Family.ViewExtensions);
		const FSceneViewExtensionContext Context{Family, Viewport};
		std::erase_if(Active, [&](const auto& Extension) { return !Extension->IsActiveThisFrame(Context); });
		std::stable_sort(Active.begin(), Active.end(), [](const auto& A, const auto& B) {
			return A->GetPriority() > B->GetPriority();
		});
		Family.ViewExtensions = std::move(Active);
		for (const auto& Extension : Family.GetViewExtensions()) Extension->SetupViewFamily(Family.Options);
		for (auto& View : Family.GetViews())
			for (const auto& Extension : Family.GetViewExtensions()) Extension->SetupView(Family, View);
	}

	auto AddSceneView(FSceneViewInitOptions InitOptions) -> void
	{
		checkf(InitOptions.ViewFamily, "AddSceneView requires a destination view family");
		auto& Family = *InitOptions.ViewFamily;
		if (Family.Scene) InitOptions.FeatureLevel = Family.Scene->GetFeatureLevel();
		auto& View = Family.Views.emplace_back(std::move(InitOptions));
		if (Family.Scene && Family.Scene->HasMaterialQualityOverride())
			View.MaterialQualityOverride = Family.Scene->GetMaterialQuality();
	}

	auto IRendererModule::BeginRenderingViewFamily(FSceneViewFamily Family, std::function<void(FSceneViewFamilyResult)> OnRendered,
		const FSceneViewport* Viewport) -> void
	{
		FViewFamilyOutput Output;
		if (OnRendered)
			Output.FinishOutput = [OnRendered = std::move(OnRendered)](FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult Result) {
				OnRendered(std::move(Result));
			};
		BeginRenderingViewFamily(std::move(Family), std::move(Output), Viewport);
	}

	auto IRendererModule::BeginRenderingViewFamily(FSceneViewFamily Family, FViewFamilyOutput Output, const FSceneViewport* Viewport) -> void
	{
		CheckGameThread();
		checkf(!Family.RenderTarget || !Output.AcquireOutput, "A view family must have a single output source.");
		FSceneViewExtensions::SetupViewExtensions(Family, Viewport);
		if (auto* World = Family.Scene ? Family.Scene->GetWorld() : nullptr) World->SendAllEndOfFrameUpdates();
		SealForRenderQueue(Family);
		ENQUEUE_RENDER_COMMAND(RenderViewFamily)(
			[this, Family = std::move(Family), Output = std::move(Output)](FRHICommandListImmediate& Commands) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				SubmitFamily_RenderThread(Commands, Family, Output);
			});
	}

	FSceneViewFamily::FSceneViewFamily(FSceneInterface* InScene, FSceneViewInitOptions View, FSceneViewRenderOptions InOptions, bool bPresent)
		: Scene(InScene), Options(std::move(InOptions)), bPresentOutput(bPresent)
	{
		View.ViewFamily = this;
		AddSceneView(std::move(View));
	}

	auto IRendererModule::SubmitFamily_RenderThread(FRHICommandListImmediate& Commands, const FSceneViewFamily& Family, const FViewFamilyOutput& Output) -> void
	{
		const auto Target = Output.AcquireOutput ? Output.AcquireOutput(Commands) : Family.RenderTarget;
		FSceneViewFamilyResult Result;
		if (Target) Result = RenderViewFamily_RenderThread(Commands, Family, Target);
		if (Output.FinishOutput) Output.FinishOutput(Commands, Target, std::move(Result));
	}
}
