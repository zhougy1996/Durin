#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Rendering/MonaReview.h"

#include "Rendering/ViewportPresentation.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHITransition.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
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
			constexpr uint32 Stride = sizeof(FMonaQuadInstance);
			constexpr auto Rate = FRHIVertexElementIdentity::EInputRate::Instance;
			Elements[0] = FVertexElement(0, offsetof(FMonaQuadInstance, Position), EVertexElementType::Float4, 0, Stride, Rate);
			Elements[1] = FVertexElement(0, offsetof(FMonaQuadInstance, UV), EVertexElementType::Float4, 1, Stride, Rate);
			Elements[2] = FVertexElement(0, offsetof(FMonaQuadInstance, Color), EVertexElementType::UByte4N, 2, Stride, Rate);
			Elements[3] = FVertexElement(0, offsetof(FMonaQuadInstance, Source), EVertexElementType::Float1, 3, Stride, Rate);
			Elements[4] = FVertexElement(0, offsetof(FMonaQuadInstance, HalfExtent), EVertexElementType::Float2, 4, Stride, Rate);
			Elements[5] = FVertexElement(0, offsetof(FMonaQuadInstance, Shape), EVertexElementType::Float2, 5, Stride, Rate);
			Elements[6] = FVertexElement(0, offsetof(FMonaQuadInstance, Shape) + offsetof(FMonaBoxShape, OutlineColor),
				EVertexElementType::UByte4N, 6, Stride, Rate);
			Elements[7] = FVertexElement(0, offsetof(FMonaQuadInstance, Sides), EVertexElementType::Float4, 7, Stride, Rate);
			Elements[8] = FVertexElement(0, offsetof(FMonaQuadInstance, FractionsAC), EVertexElementType::Float4, 8, Stride, Rate);
			Elements[9] = FVertexElement(0, offsetof(FMonaQuadInstance, FractionsBD), EVertexElementType::Float4, 9, Stride, Rate);
			FGraphicsPipelineStateInitializer Init;
			Init.RenderTargetLayout = Layout;
			Init.BoundShaders.VertexShader = VS.GetRHIShader();
			Init.BoundShaders.FragmentShader = PS.GetRHIShader();
			if (!Declaration) Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
			Init.VertexDeclaration = Declaration;
			Init.BlendState = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
			Init.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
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
			auto Result = LoadCookedShaderRuntimeRequest("Mona.Surface", Members, R->Map);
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
	static auto ResolveText(FRHICommandListImmediate& Cmd, FSurfaceBuffers& Buffers, const FMonaSurfaceSubmission& Submission,
		std::span<FTextureRHIRef> Textures, uint64& Uploaded) -> void
	{
		for (auto& Pair : Buffers.Textures) Pair.second.bVisible = false;
		for (size_t Index = 0; Index < Submission.Resources.size(); ++Index)
		{
			const auto& Resource = Submission.Resources[Index];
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
				if (!Run.Texture) continue;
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
			Textures[Index] = Run.Texture;
		}
		std::erase_if(Buffers.Textures, [](const auto& Pair) { return !Pair.second.bVisible; });
	}

	auto FSurfaceBuffers::UpdateInstances(FRHICommandListImmediate& Cmd, const FMonaBatchData& Batch) -> uint32
	{
		// Compare the final stream actually bound by this surface, after viewport compaction.
		if (UploadedInstances == Batch.Instances) return 0;
		const auto Previous = std::exchange(UploadedInstances, Batch.Instances);
		const auto& Instances = Batch.GetQuads();
		if (Instances.empty()) return 0;

		constexpr uint32 Stride = sizeof(FMonaQuadInstance);
		const auto Size = static_cast<uint32>(Instances.size()) * Stride;
		if (Previous && Previous->size() == Instances.size())
		{
			// Keep one contiguous write even if several disjoint runs changed.
			auto Unchanged = [&](size_t I) {
				return std::memcmp(&(*Previous)[I], &Instances[I], Stride) == 0;
			};
			size_t First = 0, End = Instances.size();
			while (First < End && Unchanged(First)) ++First;
			while (First < End && Unchanged(End - 1)) --End;
			if (First == End) return 0;
			if (First || End < Instances.size())
			{
				const auto Bytes = static_cast<uint32>(End - First) * Stride;
				Cmd.WriteBuffer(Quads, Instances.data() + First, Bytes, static_cast<uint32>(First) * Stride);
				Cmd.Transition({Quads, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
				return Bytes;
			}
		}

		if (!Quads || Quads->GetSize() < Size)
		{
			auto Desc = FRHIBufferCreateDesc::CreateVertex("MonaQuads", std::max(4096u, Size));
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			Quads = GDynamicRHI->RHICreateBuffer(Cmd, Desc);
		}
		void* Data = GDynamicRHI->RHILockBuffer(Cmd, Quads, 0, Size, EResourceLockMode::WriteOnlyDiscard);
		std::memcpy(Data, Instances.data(), Size);
		GDynamicRHI->RHIUnlockBuffer(Cmd, Quads);
		Cmd.Transition({Quads, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
		return Size;
	}

	auto FMonaRHIRenderingPolicy::DrawElements(FRHICommandListImmediate& Cmd, FRHITexture* Back, FSurfaceResources& R,
		FSurfaceBuffers& Buffers, const FMonaSurfaceSubmission& Submission, ERHIAccess Before, FConsumedViewportOutputs& Outputs) -> bool
	{
		const bool bOverlay = Before != ERHIAccess::Discard;
		if (!R.Transparent || !R.Sampler || !Back || Back->GetSizeX() != Submission.Pixels.x || Back->GetSizeY() != Submission.Pixels.y) return false;
		const auto Start = Review::Now();
		uint64 TextureBytes = 0, Draws = 0;
		auto Bindings = Buffers.Images.Resolve(Submission, [&Cmd, &TextureBytes](const FMonaImageData& Image) -> FTextureRHIRef {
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
		ResolveText(Cmd, Buffers, Submission, Bindings.Textures, TextureBytes);
		FRHIRenderPassInfo Pass{};
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = Back->GetFormat();
		if (bOverlay) Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
		Pass.ColorRenderTargets[0] = Back;
		if (const auto Color = Submission.WindowBackground)
			Pass.ColorClearValues[0] = FClearValueBinding((*Color & 255) / 255.f,
				((*Color >> 8) & 255) / 255.f, ((*Color >> 16) & 255) / 255.f, 1.f);
		else
			Pass.ColorClearValues[0] = FClearValueBinding(0.03f, 0.04f, 0.06f, 1.f);
		auto Pipeline = R.Pipeline(Back->GetFormat(), Pass.RenderTargetLayout);
		if (!Pipeline) return false;
		const auto CopyStart = Review::Now();
		const auto GeometryBytes = Buffers.UpdateInstances(Cmd, Submission.BatchData);
		const auto CopyEnd = Review::Now();
		Cmd.Transition({Back, Before, ERHIAccess::ColorAttachmentReadWrite});
		auto Probe = Review::CapturePasses ? Review::BeginPass(Cmd) : nullptr;
		Cmd.BeginRenderPass(Pass, "MonaSurface");
		if (!Submission.BatchData.Batches.empty())
		{
			Cmd.SetGraphicsPipelineState(*Pipeline);
			Cmd.SetViewport(0, 0, 0, Submission.Pixels.x, Submission.Pixels.y, 1);
			Cmd.BindVertexBuffer(0, Buffers.Quads, 0);
			// State belongs to this pass. A skipped producer must not become
			// the previous draw, even when it references an already bound page.
			const FMonaScissorRect* LastScissor = nullptr;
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
			for (const auto& Batch : Submission.BatchData.Batches)
			{
				if (const auto& Receipt = Submission.ReceiptFor(Batch))
				{
					const auto Generation = Receipt->GetProduced();
					if (Receipt->HasFailed() || !Generation) continue;
					Outputs.Receipts.emplace_back(Receipt, Generation);
				}
				if (!LastScissor || *LastScissor != Batch.Scissor)
				{
					const auto [X, Y, W, H] = Batch.Scissor;
					Cmd.SetScissor(X, Y, W, H);
					if (Probe) ++Probe->Scissors;
					LastScissor = &Batch.Scissor;
				}
				Bind(Bindings.TextureFor(Batch.Image), Bindings.TextureFor(Batch.Mask));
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
				Submission.SurfaceId, Submission.Generation, static_cast<int>(Submission.Pixels.x), static_cast<int>(Submission.Pixels.y)};
			S.Record = Review::Now() - Start;
			S.Copy = CopyEnd - CopyStart;
			S.Prepare = Submission.PrepareMilliseconds;
			S.WakeCauses = Submission.WakeCauses;
			S.BatchMilliseconds = Submission.BatchMilliseconds;
			S.Reused = !Submission.PaintStats.Full && !Submission.PaintStats.Painted;
			S.Uploaded = TextureBytes + GeometryBytes;
			S.PaintItems = Submission.PaintItems;
			S.Batches = Submission.BatchData.Batches.size();
			S.Draws = Draws;
			if (Buffers.Quads) S.Resident += Buffers.Quads->GetSize();
			for (const auto& Entry : Buffers.Textures) S.GlyphBytes += Entry.first->Pixels.size();
			S.ArtworkBytes = Buffers.Images.GetPixelBytes();
			S.Resident += (S.GlyphBytes + S.ArtworkBytes) * 2;
			if (Probe)
			{
				Probe->Batches = Review::MeasureBatches(Submission, Bindings);
				Probe->TextureUpload = TextureBytes;
				Probe->FullUpdates = Submission.PaintStats.Full;
				Probe->PartialUpdates = !Submission.PaintStats.Full && Submission.PaintStats.Painted != 0;
				Probe->Visited = Submission.PaintStats.Visited;
				Probe->Painted = Submission.PaintStats.Painted;
				Probe->CompiledInstances = Submission.CompiledInstances;
				Probe->ReusedRanges = Submission.ReusedRanges;
				Probe->CachedBytes = Submission.CachedBytes;
				Probe->ElementBytes = Submission.ElementBytes;
				Probe->BatchBytes = Submission.BatchData.GetQuads().capacity() * sizeof(FMonaQuadInstance)
					+ Submission.BatchData.Batches.capacity() * sizeof(FMonaRenderBatch)
					+ Submission.Resources.capacity() * sizeof(FMonaBatchResource) + Submission.Receipts.capacity() * sizeof(std::shared_ptr<FViewportOutputReceipt>);
				Probe->TextureBytes = S.GlyphBytes + S.ArtworkBytes;
				S.Pass = std::move(Probe);
			}
			Review::Append(std::move(S));
		}
		return true;
	}
}
