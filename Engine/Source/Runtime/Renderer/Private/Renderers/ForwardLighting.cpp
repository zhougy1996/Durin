#include "Renderers/ForwardLighting.h"

#include "Renderers/SceneRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "Resources/RendererResources.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Misc/Time.h"
#include "Renderers/ViewInfo.h"
#include "RDG/RDG.h"
#include "Renderers/ComputePass.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Profiling/Profiling.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ShadowMapLayout.h"
#include "Renderers/MeshPassTypes.h"
#include "SceneInfo.h"

#include "Math/Operations.h"
#include "Scene.h"
#include "LightSceneInfo.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{
		class FLightGridInjectionCS final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FLightGridInjectionCS, "LightGrid.Injection", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(LightGrid, ERDGUse::ReadWrite)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FLightGridInjectionCS, FGlobalShader, "/Engine/LightGridInjection", EShaderFrequency::Compute, "InjectLights");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightGridInjectionCS);
		const FGlobalShaderSetRegistration GLightGridShaders("Renderer", "LightGridInjection",
			EShaderRequestEligibility::GameAndEditor, {&FLightGridInjectionCS::StaticType()});
	}

	auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView&) -> FViewLightingUniform
	{
		FViewLightingUniform Result;
		Result.ViewPosition = FVector4f(0.0f);
		Result.HasDirectionalLight = MainDirectionalLight != nullptr;
		if (MainDirectionalLight) Result.Directional = PackDirectionalLight(*MainDirectionalLight);
		return Result;
	}

	auto BuildViewLightingUniform(
		const FSceneView& View,
		const FDirectionalShadow& Shadow) -> FViewLightingUniform
	{
		auto Result = BuildViewLightingUniform(Shadow.Light, View);
		const auto& Layout = Shadow.Target.Layout;
		if (Shadow.Light && Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()))
		{
			Result.DirectionalShadow.Control = {
				1.0f, static_cast<float>(Shadow.DiagnosticMode),
				Shadow.NumCascades() > 1 ? static_cast<float>(Shadow.Cascades[1].TransitionStartDepth) : 0.0f,
				Shadow.NumCascades() > 2 ? static_cast<float>(Shadow.Cascades[2].TransitionStartDepth) : 0.0f};
			Result.DirectionalShadow.ViewDepthTransform = FVector4f(
				FVector4(FVector3(Shadow.ViewDepthTransform),
					Shadow.ViewDepthTransform.w + Math::Dot(FVector3(Shadow.ViewDepthTransform), View.ViewLocation)));
			Result.DirectionalShadow.SplitDepths = {
				static_cast<float>(Shadow.SplitDepths[0]),
				static_cast<float>(Shadow.SplitDepths[1]),
				static_cast<float>(Shadow.SplitDepths[2]),
				static_cast<float>(Shadow.SplitDepths[3])};
			Result.DirectionalShadow.LightDirectionCount = {
				static_cast<float>(Shadow.LightDirection.x),
				static_cast<float>(Shadow.LightDirection.y),
				static_cast<float>(Shadow.LightDirection.z),
				static_cast<float>(Shadow.NumCascades())};
			for (uint32 CascadeIndex = 0;
				CascadeIndex < Shadow.NumCascades(); ++CascadeIndex)
			{
				const auto& Cascade = Shadow.Cascades[CascadeIndex];
				auto& Packed = Result.DirectionalShadow.Cascades[CascadeIndex];
				const auto& Rect = Layout.Regions[CascadeIndex];
				FMatrix LocalToMap(1.0);
				LocalToMap[0][0] = static_cast<double>(Rect.Width) / Layout.Width;
				LocalToMap[1][1] = static_cast<double>(Rect.Height) / Layout.Height;
				LocalToMap[3][0] = static_cast<double>(Rect.X) / Layout.Width;
				LocalToMap[3][1] = static_cast<double>(Rect.Y) / Layout.Height;
				const FMatrix TranslatedWorldToShadow = LocalToMap
					* (Cascade.WorldToShadowMatrix * Math::TranslationMatrix(View.ViewLocation));
				for (uint32 Column = 0; Column < 4; ++Column)
					for (uint32 Row = 0; Row < 4; ++Row)
						Packed.WorldToShadow[Column][Row] = static_cast<float>(
							TranslatedWorldToShadow[Row][Column]);
				Packed.TexelBias = {
					static_cast<float>(Cascade.TexelWorldSize.x),
					static_cast<float>(Cascade.TexelWorldSize.y),
					Cascade.Bias.ComparisonDepth, Cascade.Bias.NormalWorld};
				const float StepX = 1.0f / static_cast<float>(Layout.Width);
				const float StepY = 1.0f / static_cast<float>(Layout.Height);
				const float Guard = static_cast<float>(Cascade.Filter.GuardTexels);
				Packed.MapInfo = {static_cast<float>(Rect.X), static_cast<float>(Rect.Y), static_cast<float>(Rect.Width),
					Cascade.Bias.NormalizedRasterSeparation};
				Packed.Filter = {StepX, StepY, static_cast<float>(Cascade.Filter.Quality),
					Cascade.Filter.FootprintRadiusTexels};
				Packed.ValidRegion = {
					(static_cast<float>(Rect.X) + Guard) * StepX,
					(static_cast<float>(Rect.Y) + Guard) * StepY,
					(static_cast<float>(Rect.X + Rect.Width) - Guard) * StepX,
					(static_cast<float>(Rect.Y + Rect.Height) - Guard) * StepY};
			}
		}
		return Result;
	}

	auto GetLocalLightParameters(const FSceneView& View, const FLightSceneInfo& Info) -> FForwardLocalLightUniform
	{
		FForwardLocalLightUniform Packed;
		const auto PackCommon = [&](const auto& Light) {
			Packed.PositionInverseRange = FVector4f(FVector3f(View.TranslateWorldPosition(Light.Position)), 1.0f / Light.Range);
			Packed.ColorIntensity = FVector4f(Light.Color, Light.Intensity);
		};
		if (Info.GetKind() == ELightSceneProxyKind::Point)
		{
			PackCommon(Info.GetPointProxy().GetData());
			Packed.DirectionType = FVector4f(1, 0, 0, 0);
		}
		else
		{
			const auto& Light = Info.GetSpotProxy().GetData();
			PackCommon(Light);
			Packed.DirectionType = FVector4f(FVector3f(Light.Direction), 1.0f);
			Packed.SpotCone = Info.GetSpotCone();
		}
		return Packed;
	}

	auto FSceneRenderer::PrepareViewLighting(FRHICommandListImmediate& Commands, FViewInfo& View) -> void
	{
		const FDirectionalShadow* MainShadow = nullptr;
		for (auto& Shadow : View.DirectionalShadows)
		{
			SharedResources.DirectionalShadowRenderer.PrepareResources_RenderThread(Commands, Shadow, View.Telemetry.View);
			if (Shadow.Light == View.GetMainDirectionalLight() && Shadow.HasAtlas()) MainShadow = &Shadow;
		}

		// An unavailable diagnostic must not suppress regular lighting or post-processing.
		auto& Diagnostic = View.Settings.DirectionalShadow.DiagnosticMode;
		if (!MainShadow || (Diagnostic == EDirectionalShadowDiagnosticMode::ContactShadowContribution
			&& (!FamilyPipelineState.UsesDeferredSceneColor() || MainShadow->ContactShadowLength <= 0.0f)))
			Diagnostic = EDirectionalShadowDiagnosticMode::Lit;

		using P = RendererPrivate::EMeshPipelinePass;
		const auto LitPasses = View.NumVisibleLocalLights ? View.MeshPasses.LitMeshPassMask : 0;
		const bool Forward = LitPasses & (MeshPassMask(P::Forward) | MeshPassMask(P::SortedTranslucency));
		const bool Deferred = LitPasses & MeshPassMask(P::GBuffer);
		if (!Deferred || !FamilyPipelineState.UsesDeferredSceneColor()
			|| View.Settings.DirectionalShadow.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit)
			View.StandardDeferredStart = View.NumVisibleLocalLights;
		else if (Family.Options.bEnableLocalLightVolumes)
			View.StandardDeferredStart = 0;

		const bool bBuildGrid = Forward || (Deferred && View.StandardDeferredStart != 0);
		auto& Lighting = View.Lighting;
		Lighting = MainShadow
			? BuildViewLightingUniform(View, *MainShadow)
			: BuildViewLightingUniform(View.GetMainDirectionalLight(), View);
		Lighting.NumGridLights = bBuildGrid ? static_cast<uint32>(View.NumVisibleLocalLights) : 0;
		if (const auto Light = Scene->GetSkyLight_RenderThread())
		{
			if (SkyLighting)
			{
				Lighting.EnvironmentControl.x = Light->Intensity;
				Lighting.EnvironmentControl.y = float(SkyLighting->Prefiltered->GetNumMips() - 1);
			}
			if (Light->SourceMode == ESkyLightSourceMode::SpecifiedCube)
			{
				const auto Q = Math::Inverse(Light->Rotation);
				Lighting.EnvironmentRotation = FVector4f(float(Q.x), float(Q.y), float(Q.z), float(Q.w));
			}
		}
	}

	auto FSceneRenderer::AddLightGridPass(FRDGBuilder& Graph, FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet) -> bool
	{
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		if (!View.Lighting.NumGridLights)
		{
			// Lit permutations still bind a descriptor when the runtime light count is zero.
			const auto& Empty = SharedResources.EmptyLocalLights;
			if (!Empty) return true;
			if (!Caps || Caps->MaxStorageBufferRange < Empty->GetSize()) return false;
			const auto Buffer = Graph.RegisterExternalBuffer(Empty, "Scene.EmptyLocalLights",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			View.LocalLights = Graph.CreateSRV(Buffer);
			return true;
		}

		if (!Caps) return false;
		auto Grid = BuildLocalLightGrid(View, SortedLightSet, Caps->MaxStorageBufferRange);
		if (!Grid.BufferBytes) return false;
		for (size_t Axis = 0; Axis < Grid.Groups.size(); ++Axis)
			if (Grid.Groups[Axis] > Caps->MaxComputeWorkGroupCount[Axis]) return false;

		// Upload only the input prefix. LightGridInjection writes the remaining cells and indices.
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Grid.BufferBytes, sizeof(uint32),
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::UnorderedAccess)},
			"Scene.LocalLights");
		Graph.QueueBufferUploadOwned(Buffer, 0, std::move(Grid.Upload));
		const auto Shader = GetGlobalShaderMap().GetShader<FLightGridInjectionCS>();
		auto Params = Graph.AllocParameters<FLightGridInjectionCS::FParameters>();
		Params->LightGrid = Graph.CreateUAV(Buffer);
		RendererPrivate::AddComputePass(Graph, "Scene.LightGridInjection", Params, Shader, Grid.Groups);
		View.LocalLights = Graph.CreateSRV(Buffer);
		return true;
	}

	auto BuildLocalLightGrid(const FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet,
		uint32 MaxBytes) -> FLocalLightGrid
	{
		const size_t NumLights = View.NumVisibleLocalLights;
		struct FBounds { std::array<uint32, 3> Min, Max; };
		struct FHeader
		{
			std::array<uint32, 4> ViewRectGrid;
			std::array<uint32, 4> ShiftSlicesCountList;
			FVector4f ZParams, DepthRow;
			uint32 Allocator, CellsOffset, BoundsOffset, Reserved;
		};
		static_assert(sizeof(FHeader) == 80 && sizeof(FBounds) == 24);
		const uint64 InputBytes = sizeof(FHeader) + NumLights * uint64(sizeof(FBounds) + sizeof(FForwardLocalLightUniform));
		if (!NumLights || InputBytes > MaxBytes) return {};
		const auto& Rect = View.ViewRect;
		const uint32 Width = std::max(Rect.Width, 1u), Height = std::max(Rect.Height, 1u);
		const auto Matrix = View.GetTranslatedWorldToView();
		const FVector4f DepthRow(Matrix[0][0], Matrix[1][0], Matrix[2][0], Matrix[3][0]);
		const float DepthScale = glm::length(FVector3f(DepthRow));
		const float Near = float(View.NearClipDistance) + 9.5f;
		float Far = Near + 1;
		struct FProjectedBounds { uint32 X0, X1, Y0, Y1; float NearDepth, FarDepth; };
		std::vector<FProjectedBounds> Projected;
		Projected.reserve(NumLights);
		const FMatrix WorldToClip = View.GetTranslatedWorldToClip();
		const auto PixelIndex = [](double Ndc, uint32 Extent, double Guard) {
			const double Pixel = (0.5 * Ndc + 0.5) * Extent + Guard;
			return static_cast<uint32>(std::clamp(Pixel, 0.0, double(Extent - 1)));
		};
		for (const auto& Entry : View.GetVisibleLocalLights(SortedLightSet))
		{
			const auto& Sphere = Entry.LightSceneInfo->GetBoundingSphere();
			const auto Center = View.TranslateWorldPosition(FVector3(Sphere));
			const double Radius = Sphere.w;
			FVector2 Min(1.0), Max(-1.0);
			for (uint32 Corner = 0; Corner < 8; ++Corner)
			{
				const FVector3 Sign(Corner & 1 ? 1 : -1, Corner & 2 ? 1 : -1, Corner & 4 ? 1 : -1);
				const auto Clip = WorldToClip * FVector4(Center + Sign * Radius, 1.0);
				// A box crossing the eye plane has no bounded screen projection.
				if (!Math::IsFinite(Clip) || Clip.w <= 1.e-5) { Min = FVector2(-1); Max = FVector2(1); break; }
				const FVector2 Ndc = FVector2(Clip) / Clip.w;
				Min = glm::min(Min, Ndc);
				Max = glm::max(Max, Ndc);
			}
			const float Depth = glm::dot(DepthRow, FVector4f(FVector3f(Center), 1.0f));
			const float ExtentZ = float(Radius) * DepthScale;
			Projected.push_back({PixelIndex(Min.x, Width, -1), PixelIndex(Max.x, Width, 1),
				PixelIndex(Min.y, Height, -1), PixelIndex(Max.y, Height, 1), Depth - ExtentZ, Depth + ExtentZ});
			Far = std::max(Far, Depth + ExtentZ + 10.f);
		}
		if (Projected.size() != NumLights) return {};
		uint32 Shift = 6, Slices = 32;
		std::vector<FBounds> Bounds(NumLights);
		for (;;)
		{
			const uint32 Columns = 1 + ((Width - 1) >> Shift), Rows = 1 + ((Height - 1) >> Shift);
			const float S = 4.05f, B = (std::exp2(float(Slices - 1) / S) - 1) / (Far - Near), O = 1 - Near * B;
			const auto Slice = [&](float Depth) {
				return uint32(std::clamp(std::log2(std::max(1.f, Depth * B + O)) * S, 0.f, float(Slices - 1)));
			};
			const uint64 Cells = uint64(Columns) * Rows * Slices;
			uint64 Bytes = InputBytes + Cells * 8;
			for (size_t I = 0; I < Bounds.size() && Bytes <= MaxBytes; ++I)
			{
				const auto& P = Projected[I];
				auto& Range = Bounds[I];
				Range.Min = {P.X0 >> Shift, P.Y0 >> Shift, Slice(P.NearDepth)};
				Range.Max = {P.X1 >> Shift, P.Y1 >> Shift, Slice(P.FarDepth)};
				Bytes += uint64(Range.Max[0] - Range.Min[0] + 1) * (Range.Max[1] - Range.Min[1] + 1)
					* (Range.Max[2] - Range.Min[2] + 1) * 4;
			}
			if (Bytes <= MaxBytes)
			{
				const FHeader Header{{Rect.X, Rect.Y, Columns, Rows}, {Shift, Slices, uint32(NumLights), uint32(InputBytes + Cells * 8)},
					{B, O, S, 0}, DepthRow, 0, uint32(InputBytes), uint32(sizeof(FHeader) + NumLights * sizeof(FForwardLocalLightUniform)), 0};
				FLocalLightGrid Result{FByteBuffer(size_t(InputBytes)), uint32(Bytes), {(Columns+3)/4, (Rows+3)/4, (Slices+3)/4}};
				std::memcpy(Result.Upload.data(), &Header, sizeof(Header));
				const auto PackSample = RendererSamples::LocalLightPack.Get();
				const auto PackStart = PackSample ? FTime::Nanoseconds() : 0;
				auto* Dest = Result.Upload.data() + sizeof(Header);
				for (const auto& Entry : View.GetVisibleLocalLights(SortedLightSet))
				{
					const auto Record = GetLocalLightParameters(View, *Entry.LightSceneInfo);
					std::memcpy(Dest, &Record, sizeof(Record));
					Dest += sizeof(Record);
				}
				if (PackSample) PackSample(FTime::Nanoseconds() - PackStart);
				std::memcpy(Result.Upload.data() + Header.BoundsOffset, Bounds.data(), Bounds.size() * sizeof(FBounds));

				return Result;
			}
			if ((Columns > 1 || Rows > 1) && Shift < 31) ++Shift;
			else if (Slices > 1) Slices /= 2;
			else return {};
		}
	}
}
