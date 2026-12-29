#include "Renderers/SceneColorRendering.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"

#include "RHICommandList.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FSceneColorPassResources)

	auto AddSceneColorPasses(
		FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs
	) -> bool
	{
		auto Parameters = Graph.AllocParameters<FSceneColorPassResources>();
		Parameters->View = Inputs.ViewUniform;
		Parameters->BasePass = Inputs.BasePass;
		Parameters->InstanceCulling.Scene = Inputs.SceneUniform;
		Parameters->RenderTargets[0] = {
			.Texture = Inputs.BaseScene.Color.Texture,
			.Range = {ERHITextureAspect::Color, 0, 1, 0, 1}
		};
		Parameters->RenderTargets.DepthStencil = {
			.Texture = Inputs.BaseScene.Depth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}
		};
		const auto& Mode = Inputs.View.Settings.Mode;
		auto* Pass = Mode.RenderMode == ERenderMode::Lit && Mode.RasterMode == ERasterMode::Solid
			? Inputs.MeshPasses.Find(RendererPrivate::EMeshPipelinePass::SortedTranslucency) : nullptr;
		return RendererPrivate::AddMeshPass(Graph, RDG_EVENT_NAME(SceneColorPassName), Pass,
			Inputs.View.ViewRect, Parameters).has_value();
	}
} // namespace Durin
