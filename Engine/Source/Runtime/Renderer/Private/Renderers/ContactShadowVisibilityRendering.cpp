#include "Renderers/ContactShadowVisibilityRendering.h"
#include "RenderGraphUtils.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/ScreenPass.h"

#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RDG/RDGParameterStruct.h"
#include "GBufferGraphOutput.h"
#include "Renderers/DirectionalShadowView.h"
#include "Math/Operations.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	namespace
	{
		struct alignas(16) FContactVisibilityUniform
		{
			float InverseViewProjection[16]{};
			float ViewProjection[16]{};
			float ToLightMaxDistance[4]{};
			float SurfaceBias[4]{1.5f, 0.0005f, 0.0f, 0.0f};
			float Viewport[4]{1.0f, 1.0f, 0.0f, 0.0f};
			float Trace[4]{48.0f, 0.0f, 0.0f, 0.0f};
			static auto GetShaderConstantMembers() -> std::span<const FShaderConstantMember>;
		};
		static_assert(sizeof(FContactVisibilityUniform) == 192);

		auto FContactVisibilityUniform::GetShaderConstantMembers()
			-> std::span<const FShaderConstantMember>
		{
			static const std::array Members{
				FShaderConstantMember{"InverseViewProjection", offsetof(FContactVisibilityUniform, InverseViewProjection), 64},
				FShaderConstantMember{"ViewProjection", offsetof(FContactVisibilityUniform, ViewProjection), 64},
				FShaderConstantMember{"ToLightMaxDistance", offsetof(FContactVisibilityUniform, ToLightMaxDistance), 16},
				FShaderConstantMember{"SurfaceBias", offsetof(FContactVisibilityUniform, SurfaceBias), 16},
				FShaderConstantMember{"Viewport", offsetof(FContactVisibilityUniform, Viewport), 16},
				FShaderConstantMember{"Trace", offsetof(FContactVisibilityUniform, Trace), 16}};
			return Members;
		}

		class FContactVisibilityVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityVertexShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Vertex, "VertexMain");
		};

		class FContactVisibilityFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FContactVisibilityFragmentShader,
				"FContactShadowGraphicsPassParameters", ERDGAccessDomain::Graphics)
				RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_UNIFORM_BUFFER_LAYOUT(Params, FContactVisibilityUniform)
				RENDER_TARGET_BINDING_SLOTS()
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityFragmentShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Fragment,
				"ContactVisibilityFragmentMain");
		};

		class FContactVisibilityComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FContactVisibilityComputeShader,
				"FContactShadowComputePassParameters", ERDGAccessDomain::Compute)
				RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_UNIFORM_BUFFER_LAYOUT(Params, FContactVisibilityUniform)
				RDG_SHADER_TEXTURE_UAV(ContactVisibilityOutput, "RWTexture2D", ERDGUse::Write, true)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityComputeShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Compute,
				"ContactVisibilityComputeMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityComputeShader);
		const FGlobalShaderSetRegistration GContactComputeShaderSet(
			"Renderer", "ContactVisibility.Compute",
			EShaderRequestEligibility::GameAndEditor,
			{&FContactVisibilityComputeShader::StaticType()});
		const FGlobalShaderSetRegistration GContactFragmentShaderSet(
			"Renderer", "ContactVisibility.Fragment",
			EShaderRequestEligibility::GameAndEditor,
			{&FContactVisibilityVertexShader::StaticType(),
			 &FContactVisibilityFragmentShader::StaticType()});

		auto CreateContactVisibilityUniformBuffer(FRHICommandListImmediate& CommandList,
			const FSceneView& View, const FDirectionalShadow& Shadow) -> FRHIUniformBufferRange
		{
			FMatrix InverseViewProjection;
			if (!Math::TryInverse(View.GetTranslatedWorldToClip(), InverseViewProjection, 1.0e-8))
				return {};
			FContactVisibilityUniform Uniform;
			for (uint32 Row = 0; Row < 4; ++Row)
				for (uint32 Col = 0; Col < 4; ++Col)
				{
					Uniform.InverseViewProjection[Row * 4 + Col] =
						static_cast<float>(InverseViewProjection[Col][Row]);
					Uniform.ViewProjection[Row * 4 + Col] =
						static_cast<float>(View.GetTranslatedWorldToClip()[Col][Row]);
				}
			const FVector3 ToLight = -Shadow.LightDirection;
			Uniform.ToLightMaxDistance[0] = static_cast<float>(ToLight.x);
			Uniform.ToLightMaxDistance[1] = static_cast<float>(ToLight.y);
			Uniform.ToLightMaxDistance[2] = static_cast<float>(ToLight.z);
			Uniform.ToLightMaxDistance[3] = Shadow.ContactShadowLength;
			Uniform.Viewport[0] = 1.0f / static_cast<float>(View.ViewRect.Width);
			Uniform.Viewport[1] = 1.0f / static_cast<float>(View.ViewRect.Height);
			Uniform.Viewport[2] = static_cast<float>(View.ViewRect.X);
			Uniform.Viewport[3] = static_cast<float>(View.ViewRect.Y);

			return CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		}

	} // namespace

	struct FPreparedContactShadow
	{
		using FFragmentPayload = RendererPrivate::TGlobalScreenPass<FContactVisibilityVertexShader, FContactVisibilityFragmentShader>;
		using FComputePayload = TShaderMapRef<FContactVisibilityComputeShader>;
		ContactShadow::FRouteDecision Decision;
		std::variant<std::monostate, FComputePayload, FFragmentPayload> Draw;
	};

	auto ContactShadow::SelectRoute(const FRouteInputs& Inputs)
		-> FRouteDecision
	{
		if (!Inputs.bRequested)
			return {ERoute::FactorOne, ERouteReason::DisabledOrUnneeded};
		if (!Inputs.bInputsValid)
			return {ERoute::FactorOne, ERouteReason::InvalidInputs};
		if (Inputs.Width == 0 || Inputs.Height == 0)
			return {ERoute::FactorOne, ERouteReason::InvalidExtent};
		const uint32 GroupCountX = CalculateGroupCount(Inputs.Width);
		const uint32 GroupCountY = CalculateGroupCount(Inputs.Height);
		const bool bComputeExtentSupported = Inputs.MaxGroupCountX != 0
			&& Inputs.MaxGroupCountY != 0 && GroupCountX <= Inputs.MaxGroupCountX
			&& GroupCountY <= Inputs.MaxGroupCountY;
		if (Inputs.bComputePayloadReady && Inputs.bComputeTargetReady
			&& bComputeExtentSupported)
			return {ERoute::Compute, ERouteReason::Compute};
		ERouteReason FragmentReason = ERouteReason::ComputePayloadUnavailable;
		if (!Inputs.bComputeTargetReady)
			FragmentReason = ERouteReason::ComputeTargetUnavailable;
		else if (Inputs.bComputePayloadReady && !bComputeExtentSupported)
			FragmentReason = ERouteReason::ComputeExtentUnsupported;
		if (Inputs.bFragmentReady)
			return {ERoute::Fragment, FragmentReason};
		return {ERoute::FactorOne, ERouteReason::FragmentUnavailable};
	}

	static auto DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibility", Width, Height, EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
			.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
	}
	static auto DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibilityCompute", Width, Height,
			EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::Storage
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy);
	}

	static auto PrepareContactComputeDraw() -> std::optional<FPreparedContactShadow::FComputePayload>
	{
		auto Shader = GetGlobalShaderMap().GetShader<FContactVisibilityComputeShader>();
		if (!Shader.GetRHIShader(false)) return {};
		return Shader;
	}

	auto PrepareContactShadow_RenderThread(FRHICommandListImmediate& CommandList, const RendererPrivate::FScreenPassViewInfo& Screen,
		const FSceneView& View, FSceneTextureExtent Extent)
		-> std::shared_ptr<const FPreparedContactShadow>
	{
		const auto [Width, Height] = Extent;
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const auto Preference = View.Settings.DirectionalShadow.ContactRoutePreference;
		const bool bViewFits = View.ViewRect.X <= Width && View.ViewRect.Y <= Height
			&& View.ViewRect.Width <= Width - View.ViewRect.X
			&& View.ViewRect.Height <= Height - View.ViewRect.Y;
		const bool bInputsValid = View.ViewRect.Width != 0
			&& View.ViewRect.Height != 0 && bViewFits;
		const bool bComputeTarget = bInputsValid && Preference != EContactShadowRoutePreference::Fragment
			&& GDynamicRHI && GDynamicRHI->RHIIsTextureSupported(DescribeComputeTarget(Width, Height));
		auto Compute = bComputeTarget ? PrepareContactComputeDraw() : std::nullopt;
		const FRHICapabilities* Capabilities =
			GDynamicRHI != nullptr ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		ContactShadow::FRouteInputs Inputs{
			.bRequested = true,
			.bInputsValid = bInputsValid,
			.bComputePayloadReady = Compute.has_value(),
			.bComputeTargetReady = bComputeTarget,
			.bFragmentReady = false,
			.Width = Width,
			.Height = Height,
			.MaxGroupCountX = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[0] : 0,
			.MaxGroupCountY = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[1] : 0};
		auto Prepared = std::make_shared<FPreparedContactShadow>();
		Prepared->Decision = ContactShadow::SelectRoute(Inputs);
		if (Prepared->Decision.Route == ContactShadow::ERoute::Compute)
			Prepared->Draw = std::move(*Compute);
		else if (bInputsValid && Preference != EContactShadowRoutePreference::Compute
			&& GDynamicRHI && GDynamicRHI->RHIIsTextureSupported(DescribeFragmentTarget(Width, Height)))
		{
			auto Fragment = RendererPrivate::TryPrepareScreenPass<FContactVisibilityVertexShader, FContactVisibilityFragmentShader>(Screen);
			Inputs.bFragmentReady = Fragment.has_value();
			Prepared->Decision = ContactShadow::SelectRoute(Inputs);
			if (Prepared->Decision.Route == ContactShadow::ERoute::Fragment)
				Prepared->Draw = std::move(*Fragment);
		}
		return Prepared;
	}

	auto AddContactShadowVisibilityPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FContactShadowFeatureInputs& Inputs) -> FContactShadowGraphOutput
	{
		using ERoute = ContactShadow::ERoute;
		const auto& Prepared = Inputs.Prepared;
		if (!Prepared || Inputs.Shadow.ContactShadowLength <= 0.0f || !Inputs.GBuffer.bHasDrawCommands) return {};

		const auto Route = Prepared->Decision.Route;
		const auto [Width, Height] = Inputs.Extent;
		const auto& GBuffer = Inputs.GBuffer;
		const auto& Textures = GBuffer.Textures;
		const bool bHasInputs = Textures && GBuffer.Depth
			&& std::ranges::all_of(Textures->Colors, [](auto Color) { return Color != nullptr; });
		const auto UniformBuffer = Route != ERoute::FactorOne && bHasInputs
			? CreateContactVisibilityUniformBuffer(Commands, Inputs.View, Inputs.Shadow)
			: FRHIUniformBufferRange{};
		if (!UniformBuffer.Buffer) return {};

		const bool bCompute = Route == ERoute::Compute;
		const auto Visibility = Graph.CreateTexture({
			.Texture = bCompute ? DescribeComputeTarget(Width, Height) : DescribeFragmentTarget(Width, Height)},
			bCompute ? "Scene.ContactShadowVisibility.Compute" : "Scene.ContactShadowVisibility.Fragment");
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		auto FillCommonParameters = [&](auto& Parameters) {
			Parameters.Params = UniformBuffer;
			Parameters.GBufferMaterial = Graph.CreateSRV(Textures->Colors[0], ColorRange);
			Parameters.GBufferNormals = Graph.CreateSRV(Textures->Colors[1], ColorRange);
			Parameters.GBufferSurface = Graph.CreateSRV(Textures->Colors[2], ColorRange);
			Parameters.SceneDepth = Graph.CreateSRV(GBuffer.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		};
		FRDGPassHandle Pass;
		if (bCompute)
		{
			auto P = Graph.AllocParameters<FContactVisibilityComputeShader::FParameters>();
			FillCommonParameters(*P);
			P->ContactVisibilityOutput = Graph.CreateUAV(Visibility, ColorRange);
			const auto& Draw = std::get<FPreparedContactShadow::FComputePayload>(Prepared->Draw);
			Pass = FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME(ContactShadowVisibilityPassName),
				ERDGPassFlags::AsyncCompute, Draw, P,
				{ContactShadow::CalculateGroupCount(Width), ContactShadow::CalculateGroupCount(Height), 1});
		}
		else
		{
			auto P = Graph.AllocParameters<FContactVisibilityFragmentShader::FParameters>();
			FillCommonParameters(*P);
			auto Output = FScreenPassRenderTarget::FromRect(Visibility, Inputs.View.ViewRect, ERHIRenderTargetLoadAction::Clear);
			Output.ClearValue = FClearValueBinding(1.f, 1.f, 1.f, 1.f);
			P->RenderTargets[0] = Output.GetRenderTargetBinding();
			const auto& Draw = std::get<FPreparedContactShadow::FFragmentPayload>(Prepared->Draw);
			Pass = RendererPrivate::AddDrawScreenPass(Graph, RDG_EVENT_NAME(ContactShadowVisibilityPassName), Inputs.Screen,
				Output.GetViewport(), Draw, P);
		}
		return {.Visibility = Visibility, .Pass = Pass,
			.Route = bCompute ? EContactShadowExecutionRoute::Compute : EContactShadowExecutionRoute::Fragment};
	}
} // namespace Durin
