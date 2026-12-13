#include "Renderers/ForwardLighting.h"

#include "Renderers/SceneRenderer.h"
#include "Resources/RendererResources.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Misc/Time.h"
#include "Renderers/ViewInfo.h"
#include "RDG/RDG.h"
#include "Renderers/ComputePass.h"
#include "RenderPipelineCreation.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Profiling/Profiling.h"
#include "Renderers/DirectionalShadowView.h"

#include "Math/Operations.h"
#include "Scene.h"
#include "SceneInfo.h"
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

		auto IsValidColor(const FVector3f& Color) -> bool
		{
			return Math::IsFinite(Color) && Color.x >= 0.0f
				&& Color.y >= 0.0f && Color.z >= 0.0f;
		}

		auto IsValidDirection(const FVector3& Direction) -> bool
		{
			return Math::IsFinite(Direction)
				&& Math::LengthSquared(Direction) > 1.0e-8;
		}

		auto IsEnabled(float Intensity) -> bool
		{
			return std::isfinite(Intensity) && Intensity > 0.0f;
		}

	}

	static bool IsValidLight(const FLightSceneInfo& Info)
	{
		const auto IsValidLocal = [](const auto& Data) {
			return Math::IsFinite(Data.Position) && IsValidColor(Data.Color) && IsEnabled(Data.Intensity)
				&& std::isfinite(Data.Range) && Data.Range > 0.0f;
		};
		switch (Info.GetKind())
		{
		case ELightSceneProxyKind::Directional:
		{
			const auto& Data = Info.GetDirectionalProxy().GetData();
			return IsValidDirection(Data.Direction) && IsValidColor(Data.Color) && IsEnabled(Data.Intensity);
		}
		case ELightSceneProxyKind::Point:
			return IsValidLocal(Info.GetPointProxy().GetData());
		case ELightSceneProxyKind::Spot:
		{
			const auto& Data = Info.GetSpotProxy().GetData();
			return IsValidLocal(Data) && IsValidDirection(Data.Direction)
				&& std::isfinite(Data.InnerConeAngle) && std::isfinite(Data.OuterConeAngle)
				&& Data.InnerConeAngle >= 0.0f && Data.InnerConeAngle <= Data.OuterConeAngle && Data.OuterConeAngle < 90.0f;
		}
		}
		return false;
	}

	void FSceneRenderer::GatherAndSortLights(FSortedLightSetSceneInfo& Result) const
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GatherAndSortLights");
		Result = {};
		for (const auto* Info : Scene->GetLightSceneInfos())
		{
			if (std::ranges::any_of(Views, [Info](const FViewInfo& View) { return Info->ShouldRenderLight(View); })
				&& IsValidLight(*Info))
				Result.SortedLights.emplace_back(Info);
		}
		Result.SortLights();
	}

	FSortedLightSceneInfo::FSortedLightSceneInfo(const FLightSceneInfo* InLightSceneInfo)
		: LightSceneInfo(InLightSceneInfo)
	{
		switch (LightSceneInfo->GetKind())
		{
		case ELightSceneProxyKind::Point: SortKey = ESortKey::Point; break;
		case ELightSceneProxyKind::Spot: SortKey = ESortKey::Spot; break;
		case ELightSceneProxyKind::Directional:
			SortKey = ESortKey::Directional;
			bClusteredDeferredNotSupported = true;
			break;
		}
	}

	void FSortedLightSetSceneInfo::SortLights()
	{
		std::ranges::sort(SortedLights, [](const auto& A, const auto& B) {
			if (A.bClusteredDeferredNotSupported != B.bClusteredDeferredNotSupported)
				return !A.bClusteredDeferredNotSupported;
			if (A.SortKey != B.SortKey) return A.SortKey < B.SortKey;
			return A.LightSceneInfo->GetId().Value < B.LightSceneInfo->GetId().Value;
		});
		const auto FirstStandard = std::ranges::partition_point(SortedLights,
			[](const auto& Light) { return !Light.bClusteredDeferredNotSupported; });
		const auto FirstDirectional = std::ranges::partition_point(SortedLights,
			[](const auto& Light) { return Light.SortKey != FSortedLightSceneInfo::ESortKey::Directional; });
		ClusteredSupportedEnd = static_cast<size_t>(FirstStandard - SortedLights.begin());
		LocalLightsEnd = static_cast<size_t>(FirstDirectional - SortedLights.begin());
	}

	auto FSortedLightSetSceneInfo::FindMainDirectionalLight(const FViewInfo& View) const -> const FDirectionalLightSceneProxy*
	{
		const FDirectionalLightSceneProxy* Selected = nullptr;
		std::pair<int32, double> SelectedRank{};
		for (const auto& Entry : GetDirectionalLights())
		{
			if (!Entry.LightSceneInfo->ShouldRenderLight(View)) continue;
			const auto& Light = Entry.LightSceneInfo->GetDirectionalProxy();
			const auto& Data = Light.GetData();
			const auto Rank = std::pair{Data.ForwardShadingPriority,
				Math::LengthSquared(FVector3(Data.Color) * static_cast<double>(Data.Intensity))};
			if (!Selected || Rank > SelectedRank)
			{
				Selected = &Light;
				SelectedRank = Rank;
			}
		}
		return Selected;
	}

	auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView& View,
		const FPreparedDirectionalShadowView* Shadow) -> FViewLightingUniform
	{
		FViewLightingUniform Result;
		Result.ViewPosition = FVector4f(0.0f);
		Result.Counts[0] = MainDirectionalLight != nullptr;
		if (MainDirectionalLight)
		{
			const auto& Light = MainDirectionalLight->GetData();
			Result.Directional.Direction = FVector4f(FVector3f(Light.Direction), 0.0f);
			Result.Directional.ColorIntensity = FVector4f(Light.Color, Light.Intensity);
		}
		if (Shadow != nullptr && Shadow->bEnabled
			&& MainDirectionalLight
			&& Shadow->LightId == MainDirectionalLight->GetDesc().Id)
		{
			Result.DirectionalShadow.Control = {
				1.0f, static_cast<float>(Shadow->DiagnosticMode),
				static_cast<float>(Shadow->CascadeCount),
				static_cast<float>(Shadow->Candidate)};
			Result.DirectionalShadow.ViewDepthTransform = FVector4f(
				FVector4(FVector3(Shadow->ViewDepthTransform),
					Shadow->ViewDepthTransform.w + Math::Dot(FVector3(Shadow->ViewDepthTransform), View.ViewLocation)));
			Result.DirectionalShadow.SplitDepths = {
				static_cast<float>(Shadow->SplitDepths[0]),
				static_cast<float>(Shadow->SplitDepths[1]),
				static_cast<float>(Shadow->SplitDepths[2]),
				static_cast<float>(Shadow->SplitDepths[3])};
			if (Shadow->CascadeCount == 1)
			{
				Result.DirectionalShadow.SplitDepths.z =
					Result.DirectionalShadow.SplitDepths.y;
				Result.DirectionalShadow.SplitDepths.w =
					Result.DirectionalShadow.SplitDepths.y;
			}
			Result.DirectionalShadow.LightTransition = {
				static_cast<float>(Shadow->LightDirection.x),
				static_cast<float>(Shadow->LightDirection.y),
				static_cast<float>(Shadow->LightDirection.z),
				static_cast<float>(DirectionalShadowTransitionFraction)};
			for (uint32 CascadeIndex = 0;
				CascadeIndex < Shadow->CascadeCount; ++CascadeIndex)
			{
				const auto& Cascade = Shadow->Cascades[CascadeIndex];
				auto& Packed = Result.DirectionalShadow.Cascades[CascadeIndex];
				const FMatrix TranslatedWorldToShadow = Cascade.WorldToShadowMatrix
					* Math::TranslationMatrix(View.ViewLocation);
				for (uint32 Column = 0; Column < 4; ++Column)
					for (uint32 Row = 0; Row < 4; ++Row)
						Packed.WorldToShadow[Column][Row] = static_cast<float>(
							TranslatedWorldToShadow[Row][Column]);
				Packed.TexelBias = {
					static_cast<float>(Cascade.TexelWorldSize.x),
					static_cast<float>(Cascade.TexelWorldSize.y),
					Cascade.Bias.ComparisonDepth, Cascade.Bias.NormalWorld};
				Packed.RasterBias = {
					Cascade.Bias.RasterConstant, Cascade.Bias.RasterSlope,
					Cascade.Bias.RasterClamp,
					Cascade.Bias.NormalizedRasterSeparation};
				Packed.Filter = {
					1.0f / static_cast<float>(Shadow->Resolution),
					1.0f / static_cast<float>(Shadow->Resolution),
					static_cast<float>(Cascade.Filter.Quality),
					Cascade.Filter.FootprintRadiusTexels};
				const float Guard = Shadow->Candidate
					== EDirectionalShadowCandidate::ThreeCascades
					? static_cast<float>(Cascade.Filter.GuardTexels)
						/ static_cast<float>(Shadow->Resolution)
					: 0.0f;
				Packed.ValidRegion = {Guard, Guard, 1.0f - Guard, 1.0f - Guard};
			}
		}
		return Result;
	}

	void FViewInfo::UpdateLocalLightCounts(const FSortedLightSetSceneInfo& SortedLightSet)
	{
		const auto LocalLights = SortedLightSet.GetLocalLights();
		NumVisibleLocalLights = LocalLights.size();
		StandardDeferredStart = SortedLightSet.ClusteredSupportedEnd;
		for (size_t Index = 0; Index < LocalLights.size(); ++Index)
		{
			if (LocalLights[Index].LightSceneInfo->ShouldRenderLight(*this)) continue;
			--NumVisibleLocalLights;
			if (Index < SortedLightSet.ClusteredSupportedEnd) --StandardDeferredStart;
		}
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

	auto PrecacheLightGridPipeline() -> bool
	{
		const auto Shader = GetGlobalShaderMap().GetShader<FLightGridInjectionCS>();
		const auto Init = RendererPrivate::MakeComputePipelineInitializer(Shader, false);
		return Init.ComputeShader && FRenderPipelinePreparationBatch::PrecacheComputePipeline(Init, "Scene.LightGridInjection");
	}

	auto FSceneRenderer::AddLightGridPass(FRDGBuilder& Graph, FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet) -> bool
	{
		const auto& Resolved = View.Resolved.Scene;
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		if (!Resolved.Lighting.GetNumGridLights())
		{
			// Lit permutations still bind a descriptor when the runtime light count is zero.
			const auto& Empty = SharedResources.EmptyLocalLights;
			if (!Empty) return true;
			if (!Caps || Caps->MaxStorageBufferRange < Empty->GetSize()) return false;
			const auto Buffer = Graph.RegisterExternalBuffer(Empty, "Scene.EmptyLocalLights",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			View.GraphResources.LocalLights = Graph.CreateSRV(Buffer, 0, Empty->GetSize());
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
		Params->LightGrid = Graph.CreateUAV(Buffer, 0, Grid.BufferBytes);
		RendererPrivate::AddComputePass(Graph, "Scene.LightGridInjection", Params, Shader, Grid.Groups);
		View.GraphResources.LocalLights = Graph.CreateSRV(Buffer, 0, Grid.BufferBytes);
		return true;
	}

	auto BuildLocalLightGrid(const FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet, uint32 MaxBytes) -> FLocalLightGrid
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
