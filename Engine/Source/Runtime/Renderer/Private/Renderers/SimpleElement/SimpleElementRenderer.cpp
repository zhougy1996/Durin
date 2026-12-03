#include "Renderers/SimpleElement/SimpleElementRenderer.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"
#include "RenderPipelineCreation.h"
#include "Resources/RenderTargetLayouts.h"
#include "Renderers/SimpleElement/EditorIconAtlas.h"
#include "Misc/AssertionMacros.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	using namespace RendererEditorAssistance;

	class FSimpleLineVertexShader : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FSimpleLineVertexShader, FGlobalShader,
			"/Engine/Gizmo", EShaderFrequency::Vertex, "LineVertexMain");
	};

	class FSimpleLineFragmentShader : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FSimpleLineFragmentShader)
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Style);
		DURIN_END_SHADER_PARAMETERS();

		DURIN_DECLARE_GLOBAL_SHADER(FSimpleLineFragmentShader, FGlobalShader,
			"/Engine/Gizmo", EShaderFrequency::Fragment, "LineFragmentMain");
	};

	class FSimpleSpriteVertexShader : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FSimpleSpriteVertexShader, FGlobalShader,
			"/Engine/Gizmo", EShaderFrequency::Vertex, "IconVertexMain");
	};

	class FSimpleSpriteFragmentShader : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FSimpleSpriteFragmentShader)
			DURIN_SHADER_PARAMETER_TEXTURE(Atlas);
			DURIN_SHADER_PARAMETER_SAMPLER(AtlasSampler);
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(IconStyle);
		DURIN_END_SHADER_PARAMETERS();

		DURIN_DECLARE_GLOBAL_SHADER(FSimpleSpriteFragmentShader, FGlobalShader,
			"/Engine/Gizmo", EShaderFrequency::Fragment, "IconFragmentMain");
	};

	DURIN_IMPLEMENT_GLOBAL_SHADER(FSimpleLineVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FSimpleLineFragmentShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FSimpleSpriteVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FSimpleSpriteFragmentShader);
	namespace
	{
		const FGlobalShaderSetRegistration GSimpleLineShaderSet(
			"Renderer", "EditorAssistance.SimpleElement.Line",
			EShaderRequestEligibility::EditorOnly,
			{&FSimpleLineVertexShader::StaticType(),
			 &FSimpleLineFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GSimpleSpriteShaderSet(
			"Renderer", "EditorAssistance.SimpleElement.Sprite",
			EShaderRequestEligibility::EditorOnly,
			{&FSimpleSpriteVertexShader::StaticType(),
			 &FSimpleSpriteFragmentShader::StaticType()});

		struct FSimpleStyleUniform
		{
			float AlphaScale = 1.0f;
			FVector3f Padding{0.0f};
		};

		auto MakePipelineKey(const FSimpleElementBatchKey& Key,
			EPixelFormat OutputFormat)
			-> FSimplePipelineKey
		{
			return {
				.ShaderClass = Key.ShaderClass,
				.BlendMode = Key.BlendMode,
				.DepthPriorityGroup = Key.DepthPriorityGroup,
				.DepthConvention = Key.DepthConvention,
				.OutputFormat = OutputFormat,
			};
		}

		auto MakePipelineName(const FSimplePipelineKey& Key) -> std::string
		{
			return std::format("SimpleElement{}{}{}Pipeline",
				Key.ShaderClass == ESimpleElementShaderClass::Textured
					? "Textured" : "Untextured",
				Key.BlendMode == ESimpleElementBlendMode::Translucent
					? "Translucent" : "Opaque",
				Key.DepthPriorityGroup == ESceneDepthPriorityGroup::Foreground
					? "Foreground" : "World");
		}
	} // namespace

	struct FSimpleElementUploadBuffers
	{
		FBufferRHIRef VertexBuffer;
		FBufferRHIRef IndexBuffer;
	};

	struct FSimpleElementRenderer::FState
	{
		struct FBasePayload
		{
			FVertexDeclarationRHIRef LineVertexDeclaration;
			FVertexDeclarationRHIRef SpriteVertexDeclaration;
			FTextureRHIRef EditorIconAtlas;
			FSamplerRHIRef Sampler;
		};

		FBasePayload Base;
		std::vector<std::shared_ptr<FSimpleElementUploadBuffers>> UploadPool;
	};

	FSimpleElementRenderer::FSimpleElementRenderer()
		: State(std::make_unique<FState>())
	{
	}

	FSimpleElementRenderer::~FSimpleElementRenderer() = default;

	auto FSimpleElementRenderer::Prepare_RenderThread(
		FRHICommandListImmediate& CommandList, const FSceneView& View,
		std::span<const FSimpleElement> AdditionalElements,
		EPixelFormat OutputFormat)
		-> FPreparedSimpleElementRendering
	{
		check(IsInRenderingThread());
		FPreparedSimpleElementRendering Prepared;
		const FPreparedSimpleElements Collected =
			FSimpleElementCollector::Collect(View, AdditionalElements);
		Prepared.Statistics = Collected.Statistics;
		if (Collected.IsEmpty())
			return Prepared;
		const auto LineVertexShader = GetGlobalShaderMap().GetShader<FSimpleLineVertexShader>();
		const auto LineFragmentShader = GetGlobalShaderMap().GetShader<FSimpleLineFragmentShader>();
		const auto SpriteVertexShader = GetGlobalShaderMap().GetShader<FSimpleSpriteVertexShader>();
		const auto SpriteFragmentShader = GetGlobalShaderMap().GetShader<FSimpleSpriteFragmentShader>();
		auto& Base = State->Base;
		if (!Base.LineVertexDeclaration)
		{
			FVertexDeclarationElementList LineElements;
			LineElements[0] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, Position)),
				EVertexElementType::Float4, 0, sizeof(FSimpleElementVertex));
			LineElements[1] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, Color)),
				EVertexElementType::Float4, 1, sizeof(FSimpleElementVertex));
			LineElements[2] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, Pattern)),
				EVertexElementType::Float2, 2, sizeof(FSimpleElementVertex));
			Base.LineVertexDeclaration =
				GDynamicRHI->RHICreateVertexDeclaration(LineElements);
		}
		if (!Base.SpriteVertexDeclaration)
		{
			FVertexDeclarationElementList SpriteElements;
			SpriteElements[0] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, Position)),
				EVertexElementType::Float4, 0, sizeof(FSimpleElementVertex));
			SpriteElements[1] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, UV)),
				EVertexElementType::Float2, 1, sizeof(FSimpleElementVertex));
			SpriteElements[2] = FVertexElement(0,
				static_cast<uint8>(offsetof(FSimpleElementVertex, Color)),
				EVertexElementType::Float4, 2, sizeof(FSimpleElementVertex));
			Base.SpriteVertexDeclaration =
				GDynamicRHI->RHICreateVertexDeclaration(SpriteElements);
		}
		if (!Base.EditorIconAtlas)
		{
			const auto Pixels = BuildEditorIconAtlasPixels();
			const FRHITextureCreateDesc TextureDesc =
				FRHITextureCreateDesc::Create2D("EditorSimpleElementIconAtlas",
					FEditorIconAtlasLayout::Width,
					FEditorIconAtlasLayout::Height,
					EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource);
			Base.EditorIconAtlas =
				GDynamicRHI->RHICreateTexture(CommandList, TextureDesc);
			if (Base.EditorIconAtlas)
			{
				const FUpdateTextureRegion2D Region(0, 0, 0, 0,
					FEditorIconAtlasLayout::Width,
					FEditorIconAtlasLayout::Height);
				CommandList.UpdateTexture2D(Base.EditorIconAtlas, 0, 0, Region,
					FEditorIconAtlasLayout::RowPitchBytes,
					std::as_bytes(std::span(Pixels)));
				CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
					Base.EditorIconAtlas, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
			}
		}
		if (!Base.Sampler) Base.Sampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());

		std::vector<FSimpleElementVertex> Vertices;
		std::vector<uint32> Indices;
		Vertices.reserve(Collected.Statistics.VertexCount);
		Indices.reserve(Collected.Statistics.IndexCount);
		struct FPendingDraw
		{
			const FPreparedSimpleElementBatch* Batch = nullptr;
			uint32 StartIndex = 0;
			int32 VertexOffset = 0;
		};
		std::vector<FPendingDraw> PendingDraws;
		PendingDraws.reserve(Collected.Batches.size());
		for (const FPreparedSimpleElementBatch& Batch : Collected.Batches)
		{
			PendingDraws.push_back({
				.Batch = &Batch,
				.StartIndex = static_cast<uint32>(Indices.size()),
				.VertexOffset = static_cast<int32>(Vertices.size()),
			});
			Vertices.insert(Vertices.end(), Batch.Vertices.begin(), Batch.Vertices.end());
			Indices.insert(Indices.end(), Batch.Indices.begin(), Batch.Indices.end());
		}

		const uint32 VertexBytes =
			static_cast<uint32>(Vertices.size() * sizeof(FSimpleElementVertex));
		const uint32 IndexBytes =
			static_cast<uint32>(Indices.size() * sizeof(uint32));

		// A prepared view keeps its upload until all of its overlay draws have been recorded.
		const auto Available = std::ranges::find_if(State->UploadPool, [](const auto& Pair) {
			return Pair.use_count() == 1;
		});
		const auto& Upload = Available == State->UploadPool.end()
			? State->UploadPool.emplace_back(std::make_shared<FSimpleElementUploadBuffers>()) : *Available;
		if (!Upload->VertexBuffer || Upload->VertexBuffer->GetSize() < VertexBytes)
		{
			auto Desc = FRHIBufferCreateDesc::CreateVertex("SimpleElementVertexBuffer", std::bit_ceil(VertexBytes));
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			Upload->VertexBuffer = GDynamicRHI->RHICreateBuffer(CommandList, Desc);
		}
		if (!Upload->IndexBuffer || Upload->IndexBuffer->GetSize() < IndexBytes)
		{
			auto Desc = FRHIBufferCreateDesc::CreateIndex("SimpleElementIndexBuffer", std::bit_ceil(IndexBytes), sizeof(uint32));
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			Upload->IndexBuffer = GDynamicRHI->RHICreateBuffer(CommandList, Desc);
		}
		if (!Upload->VertexBuffer || !Upload->IndexBuffer) return Prepared;
		auto WriteDiscard = [&](FRHIBuffer* Buffer, const void* Data, uint32 Size) {
			void* Destination = CommandList.LockBuffer(Buffer, 0, Size, EResourceLockMode::WriteOnlyDiscard);
			std::memcpy(Destination, Data, Size);
			CommandList.UnlockBuffer(Buffer);
		};
		WriteDiscard(Upload->VertexBuffer, Vertices.data(), VertexBytes);
		WriteDiscard(Upload->IndexBuffer, Indices.data(), IndexBytes);
		const std::array BufferTransitions{
			FRHIBufferTransition{Upload->VertexBuffer, 0, VertexBytes,
				ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead},
			FRHIBufferTransition{Upload->IndexBuffer, 0, IndexBytes,
				ERHIAccess::TransferWrite, ERHIAccess::IndexBufferRead}};
		CommandList.TransitionBuffers(BufferTransitions);

		for (const FPendingDraw& Pending : PendingDraws)
		{
			const FPreparedSimpleElementBatch& Batch = *Pending.Batch;
			const FSimplePipelineKey Key = MakePipelineKey(
				Batch.Key, OutputFormat);
			const bool bTextured = Key.ShaderClass == ESimpleElementShaderClass::Textured;
			FTextureRHIRef Texture;
			if (bTextured)
			{
				if (Batch.Key.Texture.Kind
					== FSimpleElementTexture::EKind::EditorIconAtlas)
				{
					Texture = Base.EditorIconAtlas;
				}
				else if (Batch.Key.Texture.TextureReference)
				{
					Texture = Batch.Key.Texture.TextureReference
						->GetReferencedTexture_RenderThread();
				}
				if (!Texture)
					continue;
			}
			const auto Found = std::ranges::find(Prepared.Pipelines, Key, &FPreparedSimpleElementPipeline::Key);
			const size_t PipelineIndex = Found - Prepared.Pipelines.begin();
			if (Found == Prepared.Pipelines.end())
			{
				auto* VertexShader = bTextured ? SpriteVertexShader.GetRHIShader(false) : LineVertexShader.GetRHIShader(false);
				auto* FragmentShader = bTextured ? SpriteFragmentShader.GetRHIShader(false) : LineFragmentShader.GetRHIShader(false);
				const auto& Declaration = bTextured ? Base.SpriteVertexDeclaration : Base.LineVertexDeclaration;
				if (!VertexShader || !FragmentShader || !Declaration || (bTextured && (!Base.EditorIconAtlas || !Base.Sampler)))
					continue;
				FGraphicsPipelineStateInitializer Initializer;
				Initializer.RenderTargetLayout = RenderTargetLayouts::MakeEditorAssistanceOutput(Key.OutputFormat);
				Initializer.BoundShaders.VertexShader = VertexShader;
				Initializer.BoundShaders.FragmentShader = FragmentShader;
				Initializer.VertexDeclaration = Declaration;
				Initializer.BlendState = RHICreateBlendState({Key.BlendMode == ESimpleElementBlendMode::Translucent
						? FRHIColorBlendState::StraightAlpha()
						: FRHIColorBlendState{}});
				Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
				Initializer.DepthStencilState = RHICreateDepthStencilState({
					.bEnableTest = Key.DepthPriorityGroup == ESceneDepthPriorityGroup::World,
					.CompareOp = GetVisibleDepthCompareOp(Key.DepthConvention)});
				Initializer.PipelineLayout = bTextured ? SpriteFragmentShader.GetPipelineLayout() : LineFragmentShader.GetPipelineLayout();

				if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
				{
					auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Initializer, FName(MakePipelineName(Key)));
					if (!Request) continue;
					FRenderPipelinePreparationBatch::Add(Request);
					if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled) continue;
				}
				Prepared.Pipelines.push_back({Key, Initializer.VertexDeclaration, std::move(Initializer)});
			}
			Prepared.Draws.push_back({
				.Key = Batch.Key,
				.PipelineIndex = PipelineIndex,
				.LineShader = LineFragmentShader,
				.SpriteShader = SpriteFragmentShader,
				.Texture = std::move(Texture),
				.Sampler = Base.Sampler,
				.IndexCount = static_cast<uint32>(Batch.Indices.size()),
				.StartIndex = Pending.StartIndex,
				.VertexOffset = Pending.VertexOffset,
			});
		}
		if (!Prepared.Draws.empty()) Prepared.Upload = Upload;
		return Prepared;
	}

	auto FSimpleElementRenderer::Draw_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FPreparedSimpleElementRendering& Prepared,
		ESceneDepthPriorityGroup DepthPriorityGroup) -> void
	{
		check(IsInRenderingThread());
		if (!Prepared.Upload)
			return;
		for (const FPreparedSimpleElementDraw& Draw : Prepared.Draws)
		{
			if (Draw.Key.DepthPriorityGroup != DepthPriorityGroup)
				continue;
			SetGraphicsPipelineState(CommandList, Prepared.Pipelines[Draw.PipelineIndex].Initializer);
			CommandList.BindVertexBuffer(0, Prepared.Upload->VertexBuffer, 0);
			CommandList.BindIndexBuffer(Prepared.Upload->IndexBuffer, 0);
			const FSimpleStyleUniform Style;
			if (Draw.Key.ShaderClass == ESimpleElementShaderClass::Textured)
			{
				if (!Draw.Texture || !Draw.Sampler)
					continue;
				FSimpleSpriteFragmentShader::FParameters Parameters;
				Parameters.Atlas = Draw.Texture;
				Parameters.AtlasSampler = Draw.Sampler;
				Parameters.IconStyle = CommandList.CreateUniformBufferRange(
					&Style, sizeof(Style));
				SetShaderParameters(CommandList,
					Draw.SpriteShader,
					Parameters);
			}
			else
			{
				FSimpleLineFragmentShader::FParameters Parameters;
				Parameters.Style = CommandList.CreateUniformBufferRange(
					&Style, sizeof(Style));
				SetShaderParameters(CommandList,
					Draw.LineShader,
					Parameters);
			}
			CommandList.DrawIndexed(
				Draw.IndexCount, Draw.StartIndex, Draw.VertexOffset);
		}
	}

	auto FSimpleElementRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->Base = {};
		State->UploadPool.clear();
	}
} // namespace Durin
