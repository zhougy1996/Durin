#include "Rendering/MonaSurfaceRenderer.h"
#include "Rendering/MonaOverlay.h"
#include "Rendering/MonaReview.h"

#include "Rendering/ViewportPresentation.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHITransition.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/ShaderData.h"

namespace Durin::Mona
{
	class FMonaSurfaceVS : public FShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FMonaSurfaceVS)
		END_SHADER_PARAMETERS();
		DURIN_DECLARE_SHADER(FMonaSurfaceVS, FShader, "/Engine/MonaSurface", EShaderFrequency::Vertex, "VertexMain");
	};

	class FMonaSurfacePS : public FShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FMonaSurfacePS)
			SHADER_PARAMETER_TEXTURE(Image);
			SHADER_PARAMETER_TEXTURE(Mask);
			SHADER_PARAMETER_SAMPLER(ImageSampler);
		END_SHADER_PARAMETERS();
		DURIN_DECLARE_SHADER(FMonaSurfacePS, FShader, "/Engine/MonaSurface", EShaderFrequency::Fragment, "FragmentMain");
	};

	const FShaderProgramRegistration GMonaSurfaceProgram("Mona", "Mona.Surface",
		EShaderRequestEligibility::GameAndEditor, {&FMonaSurfaceVS::StaticType(), &FMonaSurfacePS::StaticType()});

	class FSurfaceResources
	{
	public:
		FShaderMapBase Map;
		TShaderRef<FMonaSurfaceVS> VS;
		TShaderRef<FMonaSurfacePS> PS;
		FTextureRHIRef Transparent;
		FSamplerRHIRef Sampler;
		FVertexDeclarationRHIRef Declaration;
		std::unordered_map<EPixelFormat, FGraphicsPipelineStateRHIRef> Pipelines;

		auto Pipeline(EPixelFormat Format, const FRHIRenderTargetLayout& Layout) -> FGraphicsPipelineStateRHIRef
		{
			auto& State = Pipelines[Format];
			if (State) return State;
			FVertexDeclarationElementList Elements;
			constexpr uint32 Stride = sizeof(FSurfaceQuad);
			constexpr auto Rate = FRHIVertexElementIdentity::EInputRate::Instance;
			Elements[0] = FVertexElement(0, offsetof(FSurfaceQuad, Position), EVertexElementType::Float4, 0, Stride, Rate);
			Elements[1] = FVertexElement(0, offsetof(FSurfaceQuad, UV), EVertexElementType::Float4, 1, Stride, Rate);
			Elements[2] = FVertexElement(0, offsetof(FSurfaceQuad, Color), EVertexElementType::UByte4N, 2, Stride, Rate);
			Elements[3] = FVertexElement(0, offsetof(FSurfaceQuad, Source), EVertexElementType::Float1, 3, Stride, Rate);
			Elements[4] = FVertexElement(0, offsetof(FSurfaceQuad, HalfExtent), EVertexElementType::Float2, 4, Stride, Rate);
			Elements[5] = FVertexElement(0, offsetof(FSurfaceQuad, Shape), EVertexElementType::Float2, 5, Stride, Rate);
			Elements[6] = FVertexElement(0, offsetof(FSurfaceQuad, Shape) + offsetof(FMonaBoxShape, OutlineColor),
				EVertexElementType::UByte4N, 6, Stride, Rate);
			FGraphicsPipelineStateInitializer Init;
			Init.RenderTargetLayout = Layout;
			Init.BoundShaders.VertexShader = VS.GetRHIShader();
			Init.BoundShaders.FragmentShader = PS.GetRHIShader();
			if (!Declaration) Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
			Init.VertexDeclaration = Declaration;
			Init.BlendState = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
			Init.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			Init.PipelineLayout = Map.GetMergedPipelineLayout();
			State = GDynamicRHI->RHICreateGraphicsPipelineState(FName("MonaSurface"), Init);
			return State;
		}
	};

	auto CreateSurfaceResources(FPrepareSurfaceShaders Prepare) -> std::shared_ptr<FSurfaceResources>
	{
		auto R = std::make_shared<FSurfaceResources>();
		std::array<const FShaderType*, 2> Types{&FMonaSurfaceVS::StaticType(), &FMonaSurfacePS::StaticType()};
		if (GetShaderDataDomain() == EShaderDataDomain::Cooked)
		{
			// The cooked inventory stores members in canonical type-name order.
			auto Members = Types;
			std::ranges::sort(Members, {}, &FShaderType::GetName);
			FShaderCompilerOutput Output;
			auto Result = LoadCookedShaderRuntimeRequest("Mona.Surface", Members, Output);
			if (Result) Result = R->Map.Initialize(Members, Output, FShaderCompileOptions(GetRuntimeShaderTarget()));
			if (!Result)
			{
				DURIN_ERROR("Could not load cooked Mona surface shaders: {}", Result.error());
				return {};
			}
		}
		else if (!Prepare || !Prepare(R->Map, Types)) return {};
		R->VS = TShaderRef<FMonaSurfaceVS>(static_cast<FMonaSurfaceVS*>(R->Map.GetShader(Types[0])), &R->Map);
		R->PS = TShaderRef<FMonaSurfacePS>(static_cast<FMonaSurfacePS*>(R->Map.GetShader(Types[1])), &R->Map);
		ENQUEUE_RENDER_COMMAND(CreateSurfaceDefaults)([R](FRHICommandListImmediate& Cmd) {
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			R->Sampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
			auto Desc = FRHITextureCreateDesc::Create2D("MonaTransparent", 1, 1, EPixelFormat::RGBA8_UNORM);
			Desc.Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy;
			R->Transparent = RHICreateTexture(Desc);
			if (!R->Transparent) return;
			static constexpr uint32 Pixel = 0;
			Cmd.UpdateTexture2D(R->Transparent, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4, std::as_bytes(std::span(&Pixel, 1)));
			Cmd.Transition({R->Transparent, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
		});
		return R;
	}

	// Keep only runs referenced by the latest submission. In-flight draws retain their RHI resources.
	static auto ResolveText(FRHICommandListImmediate& Cmd, FSurfaceBuffers& Buffers, FSurfacePacket& Packet, uint64& Uploaded) -> void
	{
		for (auto& Pair : Buffers.Textures) Pair.second.bVisible = false;
		for (auto& Resource : Packet.Resources)
		{
			if (!Resource.Text) continue;
			auto& Run = Buffers.Textures[Resource.Text];
			const auto& Mask = *Resource.Text;
			std::lock_guard Lock(Mask.UploadMutex);
			const bool First = !Run.Texture;
			if (First)
			{
				auto Desc = FRHITextureCreateDesc::Create2D("MonaText", Mask.Width, Mask.Height, EPixelFormat::R8_UNORM);
				Desc.Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy;
				Run.Texture = RHICreateTexture(Desc);
				if (!Run.Texture)
				{
					Resource.Texture = nullptr;
					continue;
				}
			}
			else if (Run.Revision != Mask.Revision)
				Cmd.Transition({Run.Texture, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferWrite});

			if (First || Run.Revision != Mask.Revision)
			{
				// The last shelf can still grow. Each surface may have missed different rows.
				const uint32 Y = Run.RowStart;
				const uint32 Rows = (First ? Mask.Height : Mask.RowEnd) - Y;
				const auto Data = std::span(Mask.Pixels).subspan(Y * Mask.Width, Rows * Mask.Width);
				Uploaded += Data.size_bytes();
				Cmd.UpdateTexture2D(Run.Texture, 0, 0, FUpdateTextureRegion2D(0, Y, 0, 0, Mask.Width, Rows),
					Mask.Width, std::as_bytes(Data));
				Run.Revision = Mask.Revision;
				Run.RowStart = Mask.RowStart;
				Cmd.Transition({Run.Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			}
			Run.bVisible = true;
			Resource.Texture = Run.Texture;
		}
		std::erase_if(Buffers.Textures, [](const auto& Pair) { return !Pair.second.bVisible; });
	}

	auto DrawSurface(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& R,
		FSurfaceBuffers& Buffers, FSurfacePacket& Packet, ERHIAccess Before, FConsumedViewportOutputs& Outputs) -> bool
	{
		const bool bOverlay = Before != ERHIAccess::Discard;
		if (!R.Transparent || !R.Sampler || !Back || Back->GetSizeX() != Packet.Pixels.x || Back->GetSizeY() != Packet.Pixels.y) return false;
		const auto Start = Review::Now();
		uint64 TextureBytes = 0, Draws = 0;
		ResolveText(Cmd, Buffers, Packet, TextureBytes);
		Buffers.Images.Resolve(Packet, [&Cmd, &TextureBytes](const FMonaImageData& Image) -> FTextureRHIRef {
			auto Desc = FRHITextureCreateDesc::Create2D("MonaImage", Image.Width, Image.Height, EPixelFormat::RGBA8_UNORM);
			Desc.Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy;
			auto Texture = RHICreateTexture(Desc);
			if (!Texture) return {};
			TextureBytes += Image.Pixels.size();
			Cmd.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Image.Width, Image.Height),
				Image.Width * 4, std::as_bytes(std::span(Image.Pixels)));
			Cmd.Transition({Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			return Texture;
		});
		FRHIRenderPassInfo Pass{};
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = Back->GetFormat();
		if (bOverlay) Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
		Pass.ColorRenderTargets[0] = Back;
		if (const auto Color = Packet.WindowBackground)
			Pass.ColorClearValues[0] = FClearValueBinding((*Color & 255) / 255.f,
				((*Color >> 8) & 255) / 255.f, ((*Color >> 16) & 255) / 255.f, 1.f);
		else
			Pass.ColorClearValues[0] = FClearValueBinding(0.03f, 0.04f, 0.06f, 1.f);
		auto Pipeline = R.Pipeline(Back->GetFormat(), Pass.RenderTargetLayout);
		if (!Pipeline) return false;
		const auto CopyStart = Review::Now();
		auto& Buffer = Buffers.Quads[GRenderFrameCounterRenderThread % FrameInFlight];
		if (!Packet.Quads.empty())
		{
			const auto Bytes = static_cast<uint32>(Packet.Quads.size() * sizeof(FSurfaceQuad));
			if (!Buffer || Buffer->GetSize() < Bytes)
			{
				auto Desc = FRHIBufferCreateDesc::CreateVertex("MonaQuads", std::max(4096u, Bytes));
				Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
				Buffer = GDynamicRHI->RHICreateBuffer(Cmd, Desc);
			}
			void* Data = GDynamicRHI->RHILockBuffer(Cmd, Buffer, 0, Bytes, EResourceLockMode::WriteOnlyDiscard);
			std::memcpy(Data, Packet.Quads.data(), Bytes);
			GDynamicRHI->RHIUnlockBuffer(Cmd, Buffer);
			Cmd.Transition({Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
		}
		const auto CopyEnd = Review::Now();
		Cmd.Transition({Back, Before, ERHIAccess::ColorAttachmentReadWrite});
		auto Probe = Review::CapturePasses ? Review::BeginPass(Cmd) : nullptr;
		Cmd.BeginRenderPass(Pass, "MonaSurface");
		if (!Packet.Batches.empty())
		{
			Cmd.SetGraphicsPipelineState(*Pipeline);
			Cmd.SetViewport(0, 0, 0, Packet.Pixels.x, Packet.Pixels.y, 1);
			Cmd.BindVertexBuffer(0, Buffer, 0);
			// State belongs to this pass. A skipped producer must not become
			// the previous draw, even when it references an already bound page.
			const FSurfaceScissor* LastScissor = nullptr;
			FMonaSurfacePS::FParameters Params{};
			Params.ImageSampler = R.Sampler;
			auto Bind = [&](FRHITexture* Image, FRHITexture* Mask) {
				// Both descriptors must be valid. A failed upload contributes
				// zero coverage without suppressing other instances in the batch.
				if (!Image) Image = R.Transparent;
				if (!Mask) Mask = R.Transparent;
				if (Params.Image == Image && Params.Mask == Mask) return;
				Params.Image = Image;
				Params.Mask = Mask;
				SetShaderParameters(Cmd, R.PS, Params);
				if (Probe) ++Probe->Parameters;
			};
			for (const auto& Batch : Packet.Batches)
			{
				if (Batch.Receipt)
				{
					const auto Generation = Batch.Receipt->GetProduced();
					if (Batch.Receipt->HasFailed() || !Generation) continue;
					Outputs.Receipts.emplace_back(Batch.Receipt, Generation);
				}
				if (!LastScissor || *LastScissor != Batch.Scissor)
				{
					const auto [X, Y, W, H] = Batch.Scissor;
					Cmd.SetScissor(X, Y, W, H);
					if (Probe) ++Probe->Scissors;
					LastScissor = &Batch.Scissor;
				}
				Bind(Packet.ResourceFor(Batch.Image).Texture, Packet.ResourceFor(Batch.Mask).Texture);
				Cmd.Draw({.VertexCount = 6, .InstanceCount = Batch.Count, .FirstInstance = Batch.First});
				++Draws;
			}
			// The shared pipeline must not retain a window's last sampled texture.
			if (LastScissor) Bind(nullptr, nullptr);
		}
		Cmd.EndRenderPass();
		if (Probe) Review::EndPass(Cmd, Probe, Outputs);
		if (Review::CaptureSurfaces)
		{
			Review::FSample S{GRenderFrameCounterRenderThread, bOverlay ? "overlay" : "native",
				Packet.SurfaceId, Packet.Generation, static_cast<int>(Packet.Pixels.x), static_cast<int>(Packet.Pixels.y)};
			S.Record = Review::Now() - Start;
			S.Copy = CopyEnd - CopyStart;
			S.Prepare = Packet.PrepareMilliseconds;
			S.Reused = Packet.Reused;
			S.Uploaded = TextureBytes + Packet.Quads.size() * sizeof(FSurfaceQuad);
			S.PaintItems = Packet.PaintItems;
			S.Batches = Packet.Batches.size();
			S.Draws = Draws;
			for (const auto& Slot : Buffers.Quads) if (Slot) S.Resident += Slot->GetSize();
			for (const auto& Entry : Buffers.Textures) S.GlyphBytes += Entry.first->Pixels.size();
			S.ArtworkBytes = Buffers.Images.GetPixelBytes();
			S.Resident += (S.GlyphBytes + S.ArtworkBytes) * 2;
			if (Probe)
			{
				Probe->Batches = Review::MeasureBatches(Packet);
				Probe->TextureUpload = TextureBytes;
				S.Pass = std::move(Probe);
			}
			Review::Append(std::move(S));
		}
		return true;
	}

	static auto DrawForPresent(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& R,
		FSurfaceBuffers& Buffers, FSurfacePacket& Packet, bool bOverlay, FConsumedViewportOutputs& Outputs) -> bool
	{
		const auto Before = bOverlay ? ERHIAccess::Present : ERHIAccess::Discard;
		if (!DrawSurface(Cmd, Back, R, Buffers, Packet, Before, Outputs)) return false;
		Cmd.Transition({Back, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});
		return true;
	}

	auto SubmitSurface(std::shared_ptr<FSurfaceResources> R, std::shared_ptr<FSurfaceBuffers> Buffers, FViewportRHIRef Target, FSurfacePacket Packet) -> void
	{
		ENQUEUE_RENDER_COMMAND(MonaSurface)([R, Buffers, Target, Packet = std::move(Packet)](FRHICommandListImmediate& Cmd) mutable {
			Cmd.SwitchPipeline(ERHIPipeline::Graphics);
			Cmd.BeginDrawingViewport(Target, nullptr);
			auto Back = GDynamicRHI->RHIGetViewportBackBuffer(Target);
			FConsumedViewportOutputs Outputs;
			if (DrawForPresent(Cmd, Back, *R, *Buffers, Packet, false, Outputs))
				EndDrawingViewportWithReceipts(Cmd, Target, true, std::move(Outputs));
			else Cmd.EndDrawingViewport(Target, false, false);
		});
	}

	FOverlayRenderer::FOverlayRenderer() : Resources(CreateSurfaceResources({})) {}
	FOverlayRenderer::~FOverlayRenderer() { Retire(); }

	auto FOverlayRenderer::Retire() -> void
	{
		if (Live) Live->store(false);
		Live.reset();
		Buffers.reset();
	}

	auto FOverlayRenderer::Prepare(FSurfacePacket Packet) -> FOverlayDraw
	{
		if (!Resources || Packet.Batches.empty()) return {};
		if (!Live)
		{
			Live = std::make_shared<std::atomic_bool>(true);
			Buffers = CreateSurfaceBuffers();
		}
		return [Valid = Live, R = Resources, Storage = Buffers, Packet = std::move(Packet)]
			(FRHICommandListImmediate& Cmd, FRHITexture* Target, FConsumedViewportOutputs& Outputs) mutable {
			return Valid->load() && DrawForPresent(Cmd, Target, *R, *Storage, Packet, true, Outputs);
		};
	}
}
