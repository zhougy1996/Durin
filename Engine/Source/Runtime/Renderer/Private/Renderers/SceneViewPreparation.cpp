#include "Renderers/SceneViewPreparation.h"
#include "SceneView.h"
#include "CoreGlobals.h"
#include "Misc/Time.h"
#include "RDG/RDG.h"
#include "Math/Operations.h"
#include "RHICommandList.h"

namespace Durin::RendererPrivate
{
	auto ResolveMaterialTime(FSceneView& View) -> bool
	{
		if (std::isfinite(View.MaterialTimeSeconds) && View.MaterialTimeSeconds >= 0.0) return false;
		View.MaterialTimeSeconds = FTime::Seconds() - GStartTime;
		return true;
	}

	auto SetViewportAndScissor(FRHICommandList& Commands, const FSceneViewRect& Rect, float MinDepth, float MaxDepth) -> void
	{
		Commands.SetViewport(float(Rect.X), float(Rect.Y), MinDepth, float(Rect.X + Rect.Width), float(Rect.Y + Rect.Height), MaxDepth);
		Commands.SetScissor(float(Rect.X), float(Rect.Y), float(Rect.Width), float(Rect.Height));
	}

	static auto BuildViewUniform(const FSceneView& View, EMaterialViewMode Mode) -> std::optional<FMaterialViewUniform>
	{
		FMatrix ViewToWorld;
		if (!Math::TryInverse(View.GetTranslatedWorldToView(), ViewToWorld, 1.0e-12)) return {};
		FMaterialViewUniform Uniform;
		const bool bLighting = Mode == EMaterialViewMode::Scene && View.Settings.Mode.RenderMode == ERenderMode::Lit;
		Uniform.Parameters = FVector4f(static_cast<float>(View.MaterialTimeSeconds),
			Mode == EMaterialViewMode::ShadowDepth ? 1.0f : 0.0f,
			bLighting ? 1.0f : 0.0f, bLighting && View.Settings.Mode.bEnableSpecularAA ? 1.0f : 0.0f);
		Uniform.CameraWorldPosition = FVector4f(0.0f, 0.0f, 0.0f, 1.0f);
		Uniform.Viewport = FVector4f(static_cast<float>(View.ViewRect.X), static_cast<float>(View.ViewRect.Y),
			static_cast<float>(View.ViewRect.Width), static_cast<float>(View.ViewRect.Height));
		Uniform.ReciprocalViewport = FVector4f(
			View.ViewRect.Width ? 1.0f / static_cast<float>(View.ViewRect.Width) : 0.0f,
			View.ViewRect.Height ? 1.0f / static_cast<float>(View.ViewRect.Height) : 0.0f, 0.0f, 0.0f);
		Uniform.WorldToView = Math::TransposeToFloat(View.GetTranslatedWorldToView());
		Uniform.ViewToWorld = Math::TransposeToFloat(ViewToWorld);
		Uniform.WorldToClip = Math::TransposeToFloat(View.GetTranslatedWorldToClip());
		Uniform.ViewToClip = Math::TransposeToFloat(View.ProjectionMatrix);
		Uniform.ClearColor = View.ClearColor;
		const FVector3f OriginHigh(View.ViewLocation);
		Uniform.WorldOriginHigh = FVector4f(OriginHigh, 0.0f);
		Uniform.WorldOriginLow = FVector4f(FVector3f(View.ViewLocation - FVector3(OriginHigh)), 0.0f);
		return Uniform;
	}

	auto PrepareDirectViewUniform(FRHICommandListImmediate& CommandList, const FSceneView& View) -> FRHIUniformBufferRange
	{
		const auto Uniform = BuildViewUniform(View, EMaterialViewMode::Unlit);
		return Uniform ? CommandList.CreateUniformBufferRange(&*Uniform, sizeof(*Uniform)) : FRHIUniformBufferRange{};
	}
}

namespace Durin
{
	auto FViewUniformShaderParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FViewUniformShaderParameters;
		static const std::array Members{
			MakeRDGUniformConstantsMetadata<RendererPrivate::FMaterialViewUniform>("MaterialView", offsetof(P, MaterialView)),
			MakeRDGBufferSRVMetadata<P, FRDGBufferSRVRef>("WaterData", offsetof(P, WaterData))};
		static const FRDGUniformBufferLayout Layout(Members, ERHIUniformBufferStaticSlot::View);
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FViewUniformShaderParameters", Members, &Layout);
		return &Metadata;
	}

	auto CreateViewUniformBuffer(FRDGBuilder& Graph, const FSceneView& View, EMaterialViewMode Mode, FRDGBufferSRVRef WaterData) -> FViewUniformBufferRef
	{
		const auto Uniform = RendererPrivate::BuildViewUniform(View, Mode);
		return Uniform ? Graph.CreateUniformBuffer(FViewUniformShaderParameters{*Uniform, WaterData}) : FViewUniformBufferRef{};
	}
}
