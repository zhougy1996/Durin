#include "Preview/TexturePreview.h"

#include "DynamicRHI.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderResourceCreation.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderCompilerCore.h"
#include "Texture/Texture2D.h"

namespace Durin
{
	namespace
	{
		struct FTexturePreviewVertex
		{
			FVector2f Position;
			FVector2f UV;
		};

		struct alignas(16) FTexturePreviewSettings
		{
			uint32 Channel = 0;
			uint32 DecodeNormal = 0;
			uint32 InputSRGB = 0;
			uint32 Padding = 0;
		};

		class FTexturePreviewVertexShader : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(
				FTexturePreviewVertexShader,
				FGlobalShader,
				"/Engine/TexturePreview",
				EShaderFrequency::Vertex,
				"VertexMain");
		};

		class FTexturePreviewFragmentShader : public FGlobalShader
		{
		public:
			DURIN_BEGIN_SHADER_PARAMETERS(FTexturePreviewFragmentShader)
				DURIN_SHADER_PARAMETER_TEXTURE(PreviewTexture);
				DURIN_SHADER_PARAMETER_SAMPLER(PreviewSampler);
				DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(PreviewSettings);
			DURIN_END_SHADER_PARAMETERS();

			DURIN_DECLARE_GLOBAL_SHADER(
				FTexturePreviewFragmentShader,
				FGlobalShader,
				"/Engine/TexturePreview",
				EShaderFrequency::Fragment,
				"FragmentMain");
		};

		DURIN_IMPLEMENT_GLOBAL_SHADER(FTexturePreviewVertexShader)
		DURIN_IMPLEMENT_GLOBAL_SHADER(FTexturePreviewFragmentShader)

		const FGlobalShaderSetRegistration GTexturePreviewShaderProgram(
			"DurinEd", "DurinEd.TexturePreview",
			EShaderRequestEligibility::EditorOnly,
			{&FTexturePreviewVertexShader::StaticType(),
			 &FTexturePreviewFragmentShader::StaticType()});

		class FCubePreviewFragmentShader : public FGlobalShader
		{
		public:
			DURIN_BEGIN_SHADER_PARAMETERS(FCubePreviewFragmentShader)
				DURIN_SHADER_PARAMETER_TEXTURE(PreviewCube);
				DURIN_SHADER_PARAMETER_SAMPLER(PreviewSampler);
				DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(CubeView);
			DURIN_END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCubePreviewFragmentShader, FGlobalShader, "/Engine/TexturePreview",
				EShaderFrequency::Fragment, "CubeFragmentMain");
		};

		class FCubePreviewDisplayVertexShader : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCubePreviewDisplayVertexShader, FGlobalShader, "/Engine/PostProcess",
				EShaderFrequency::Vertex, "VertexMain");
		};

		class FCubePreviewDisplayShader : public FGlobalShader
		{
		public:
			DURIN_BEGIN_SHADER_PARAMETERS(FCubePreviewDisplayShader)
				DURIN_SHADER_PARAMETER_TEXTURE(SceneColor);
				DURIN_SHADER_PARAMETER_TEXTURE(Bloom);
				DURIN_SHADER_PARAMETER_SAMPLER(SceneColorSampler);
				DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
			DURIN_END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCubePreviewDisplayShader, FGlobalShader, "/Engine/PostProcess",
				EShaderFrequency::Fragment, "FXAAFragmentMain");
		};

		DURIN_IMPLEMENT_GLOBAL_SHADER(FCubePreviewFragmentShader)
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCubePreviewDisplayVertexShader)
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCubePreviewDisplayShader)

		const FGlobalShaderSetRegistration GCubePreviewProgram(
			"DurinEd", "DurinEd.TextureCubePreview", EShaderRequestEligibility::EditorOnly,
			{&FTexturePreviewVertexShader::StaticType(), &FCubePreviewFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GCubePreviewDisplayProgram(
			"DurinEd", "DurinEd.TextureCubeDisplay", EShaderRequestEligibility::EditorOnly,
			{&FCubePreviewDisplayVertexShader::StaticType(), &FCubePreviewDisplayShader::StaticType()});

		template<class TFragment, class TVertex = FTexturePreviewVertexShader>
		struct FTexturePreviewRendererState
		{
			struct FPayload
			{
				std::shared_ptr<FShaderMapBase> ShaderMap;
				TShaderRef<TVertex> VertexShader;
				TShaderRef<TFragment> FragmentShader;
				FVertexDeclarationRHIRef VertexDeclaration;
				FGraphicsPipelineStateInitializer PipelineInitializer;
				FBufferRHIRef VertexBuffer;
				FBufferRHIRef IndexBuffer;
				FSamplerRHIRef Sampler;
			};

			FRenderResourceGeneration Generation;
			TRenderResourceCreationSlot<FPayload> Slot{
				ERenderResourceGenerationDependency::Shader
					| ERenderResourceGenerationDependency::Device};
		};

		FTexturePreviewRendererState<FTexturePreviewFragmentShader> GTexturePreviewRendererState;
		FTexturePreviewRendererState<FCubePreviewFragmentShader> GCubePreviewState;
		FTexturePreviewRendererState<FCubePreviewDisplayShader, FCubePreviewDisplayVertexShader> GCubeDisplayState;
		auto MakeTexturePreviewRenderTargetLayout(EPixelFormat Format) -> FRHIRenderTargetLayout
		{
			FRHIRenderTargetLayout Layout;
			Layout.NumColorRenderTargets = 1;
			FRHIAttachmentLayout& ColorAttachment = Layout.ColorAttachments[0].RenderTarget;
			ColorAttachment.Format = Format;
			ColorAttachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
			ColorAttachment.StoreAction = ERHIRenderTargetStoreAction::Store;
			ColorAttachment.InitialLayout = ERHITextureLayout::Undefined;
			ColorAttachment.InitialAccess = ERHIAccess::None;
			ColorAttachment.FinalLayout = ERHITextureLayout::ShaderReadOnly;
			ColorAttachment.FinalAccess = ERHIAccess::GraphicsShaderRead;
			return Layout;
		}

		template<class TFragment, class TVertex>
		auto ResolveTexturePreviewRendererResources(FRHICommandListImmediate& CommandList,
			FTexturePreviewRendererState<TFragment, TVertex>& State, EPixelFormat Format)
			-> typename FTexturePreviewRendererState<TFragment, TVertex>::FPayload*
		{
			const auto ShaderMap = GetGlobalShaderMap().FindSection(TFragment::StaticType());
			if (!ShaderMap) return nullptr;
			if (const auto* Cached = State.Slot.GetPayload(); Cached && Cached->ShaderMap != ShaderMap)
				State.Slot.Reset();
			if (State.Slot.GetFailure())
				State.Generation.Advance(ERenderResourceGenerationDependency::Manual);
			using FPayload = typename FTexturePreviewRendererState<TFragment, TVertex>::FPayload;
			using FResult = TRenderResourceCreateResult<FPayload>;
			auto* Payload = State.Slot.Resolve(
				State.Generation,
				[&CommandList, Format, &ShaderMap]() -> FResult {
					FShaderType& VertexShaderType = TVertex::StaticType();
					FShaderType& FragmentShaderType = TFragment::StaticType();
					auto MakeError = [&FragmentShaderType](auto Category, ERenderResourceCreateErrorReason Reason, std::string Cause = {}) {
						return FRenderResourceCreateError{
							.Category = Category,
							.Reason = Reason,
							.Context = "TexturePreview",
							.Identity = std::string(FragmentShaderType.GetName()),
							.Cause = std::move(Cause),
							.RetryDependencies =
								ERenderResourceGenerationDependency::Shader
								| ERenderResourceGenerationDependency::Device
								| ERenderResourceGenerationDependency::Manual,
						};
					};
					auto* VertexShader =
						static_cast<TVertex*>(
							ShaderMap->GetShader(&VertexShaderType));
					auto* FragmentShader =
						static_cast<TFragment*>(
							ShaderMap->GetShader(&FragmentShaderType));
					if (VertexShader == nullptr || FragmentShader == nullptr)
						return FResult::Failure(MakeError(
							ERenderResourceCreateErrorCategory::ShaderBinding,
							ERenderResourceCreateErrorReason::ShaderFailure, std::format("Missing preview shader '{}'.", !VertexShader ? VertexShaderType.GetName() : FragmentShaderType.GetName())));
					FPayload Candidate;
					Candidate.ShaderMap = ShaderMap;
					Candidate.VertexShader =
						TShaderRef<TVertex>(
							VertexShader, Candidate.ShaderMap.get());
					Candidate.FragmentShader =
						TShaderRef<TFragment>(
							FragmentShader, Candidate.ShaderMap.get());
					FRHIShader* VertexRHI =
						Candidate.VertexShader.GetRHIShader(false);
					FRHIShader* FragmentRHI =
						Candidate.FragmentShader.GetRHIShader(false);
					if (VertexRHI == nullptr || FragmentRHI == nullptr)
						return FResult::Failure(MakeError(ERenderResourceCreateErrorCategory::RHIResource,
							ERenderResourceCreateErrorReason::ShaderFailure, "Failed to create a published texture preview shader."));
					constexpr uint32 VertexStride =
						sizeof(FTexturePreviewVertex);
					FVertexDeclarationElementList VertexElements;
					VertexElements[0] = FVertexElement(
						0, offsetof(FTexturePreviewVertex, Position),
						EVertexElementType::Float2, 0, VertexStride);
					VertexElements[1] = FVertexElement(
						0, offsetof(FTexturePreviewVertex, UV),
						EVertexElementType::Float2, 1, VertexStride);
					Candidate.VertexDeclaration =
						GDynamicRHI->RHICreateVertexDeclaration(
							VertexElements);
					const std::array<FTexturePreviewVertex, 3> Vertices = {
						FTexturePreviewVertex{
							FVector2f{-1.0f, -1.0f},
							FVector2f{0.0f, 0.0f}},
						FTexturePreviewVertex{
							FVector2f{3.0f, -1.0f},
							FVector2f{2.0f, 0.0f}},
						FTexturePreviewVertex{
							FVector2f{-1.0f, 3.0f},
							FVector2f{0.0f, 2.0f}},
					};
					const std::array<uint32, 3> Indices = {0, 1, 2};
					FRHIBufferCreateDesc VertexBufferDesc =
						FRHIBufferCreateDesc::CreateVertex(
							"TexturePreviewFullscreenVertexBuffer",
							static_cast<uint32>(sizeof(Vertices)));
					VertexBufferDesc.Usage |= EBufferUsageFlags::Static;
					VertexBufferDesc.InitialData = {
						Vertices.data(),
						static_cast<uint32>(sizeof(Vertices))};
					Candidate.VertexBuffer =
						GDynamicRHI->RHICreateBuffer(
							CommandList, VertexBufferDesc);
					FRHIBufferCreateDesc IndexBufferDesc =
						FRHIBufferCreateDesc::CreateIndex(
							"TexturePreviewFullscreenIndexBuffer",
							static_cast<uint32>(sizeof(Indices)),
							sizeof(uint32));
					IndexBufferDesc.Usage |= EBufferUsageFlags::Static;
					IndexBufferDesc.InitialData = {
						Indices.data(),
						static_cast<uint32>(sizeof(Indices))};
					Candidate.IndexBuffer =
						GDynamicRHI->RHICreateBuffer(
							CommandList, IndexBufferDesc);
					Candidate.Sampler =
						GDynamicRHI->RHICreateSampler(
							FRHISamplerDesc::LinearClamp());
					FGraphicsPipelineStateInitializer PipelineInitializer;
					PipelineInitializer.RenderTargetLayout =
						MakeTexturePreviewRenderTargetLayout(Format);
					PipelineInitializer.BoundShaders.VertexShader =
						VertexRHI;
					PipelineInitializer.BoundShaders.FragmentShader =
						FragmentRHI;
					PipelineInitializer.VertexDeclaration =
						Candidate.VertexDeclaration;
					PipelineInitializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
					PipelineInitializer.PipelineLayout =
						Candidate.ShaderMap->GetMergedPipelineLayout();
					Candidate.PipelineInitializer = PipelineInitializer;
					return FResult::Success(std::move(Candidate));
				},
				[](const FRenderResourceCreateDiagnostic& Diagnostic) {
					if (!Diagnostic.Error)
						return;
					if (Diagnostic.Kind
						== ERenderResourceCreateDiagnosticKind::Recovery)
					{
						DURIN_INFO(
							"Recovered Texture Editor preview resources.");
						return;
					}
					DURIN_ERROR(
						"Texture Editor preview resource creation failed: category={}, generation={}/{}/{}, message={}",
						static_cast<uint8>(Diagnostic.Error->Category),
						Diagnostic.Error->AttemptedGeneration.Shader,
						Diagnostic.Error->AttemptedGeneration.Device,
						Diagnostic.Error->AttemptedGeneration.Manual,
						FormatRenderResourceCreateError(*Diagnostic.Error));
				});
			if (Payload && FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
			{
				auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Payload->PipelineInitializer, TFragment::StaticType().GetName());
				if (!Request) return nullptr;
				FRenderPipelinePreparationBatch::Add(Request);
				if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled) return nullptr;
			}
			return Payload;
		}

		template<class TFragment, class TVertex, class TBind>
		auto DrawPreviewPass(FRHICommandListImmediate& CommandList, FTexturePreviewRendererState<TFragment, TVertex>& Cache,
			const char* Name, uint32 Width, uint32 Height, EPixelFormat Format, FTextureRHIRef OutputTexture,
			float X, float Y, float DrawWidth, float DrawHeight, TBind Bind) -> FTextureRHIRef
		{
			auto* Resources = ResolveTexturePreviewRendererResources(CommandList, Cache, Format);
			if (!Resources) return nullptr;
			const auto& State = *Resources;
			if (!OutputTexture)
			{
				auto OutputDesc = FRHITextureCreateDesc::Create2D(Name, Width, Height, Format);
				OutputDesc.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
				OutputDesc.SetClearValue(FClearValueBinding(0.f, 0.f, 0.f, 0.f));
				OutputTexture = GDynamicRHI->RHICreateTexture(CommandList, OutputDesc);
			}
			if (!OutputTexture || OutputTexture->GetSizeX() != Width || OutputTexture->GetSizeY() != Height
				|| OutputTexture->GetFormat() != Format
				|| !EnumHasAnyFlags(OutputTexture->GetFlags(), ETextureCreateFlags::RenderTargetable))
				return nullptr;

			const FRHIRenderTargetLayout RenderTargetLayout = MakeTexturePreviewRenderTargetLayout(Format);
			FRHIRenderPassInfo PassInfo;
			PassInfo.RenderTargetLayout = RenderTargetLayout;
			PassInfo.ColorRenderTargets[0] = OutputTexture;
			PassInfo.ColorClearValues[0] = FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f);

			CommandList.BeginRenderPass(PassInfo, Name);
			SetGraphicsPipelineState(CommandList, State.PipelineInitializer);
			CommandList.SetViewport(X, Y, 0.0f, X + DrawWidth, Y + DrawHeight, 1.0f);
			CommandList.SetScissor(0.0f, 0.0f, static_cast<float>(Width), static_cast<float>(Height));
			CommandList.BindVertexBuffer(0, State.VertexBuffer, 0);
			CommandList.BindIndexBuffer(State.IndexBuffer, 0);

			typename TFragment::FParameters Parameters;
			Bind(Parameters, State.Sampler);
			SetShaderParameters(CommandList, State.FragmentShader, Parameters);
			CommandList.DrawIndexed(3, 0, 0);
			CommandList.EndRenderPass();
			return OutputTexture;
		}
	}

	auto RenderTexturePreview(
		FRHICommandListImmediate& CommandList,
		FRHITexture* InputTexture,
		uint32 Width,
		uint32 Height,
		FTexturePreviewOptions Options,
		FTextureRHIRef Target
	) -> FTextureRHIRef
	{
		if (!InputTexture || Width == 0 || Height == 0) return nullptr;
		const float Scale = std::min(static_cast<float>(Width) / InputTexture->GetSizeX(),
			static_cast<float>(Height) / InputTexture->GetSizeY());
		const float DrawWidth = std::max(1.0f, std::floor(InputTexture->GetSizeX() * Scale));
		const float DrawHeight = std::max(1.0f, std::floor(InputTexture->GetSizeY() * Scale));
		const float X = std::floor((Width - DrawWidth) * 0.5f);
		const float Y = std::floor((Height - DrawHeight) * 0.5f);
		FTexturePreviewSettings Settings;
		Settings.Channel = static_cast<uint32>(Options.Channel);
		Settings.DecodeNormal = Options.DecodesNormal();
		Settings.InputSRGB = GetPixelFormatInfo(InputTexture->GetFormat()).bIsSRGB;
		return DrawPreviewPass(CommandList, GTexturePreviewRendererState, "TexturePreviewChannelPass",
			Width, Height, EPixelFormat::SRGBA8_UNORM, Target, X, Y, DrawWidth, DrawHeight,
			[&](auto& Parameters, const FSamplerRHIRef& Sampler) {
				Parameters.PreviewTexture = InputTexture;
				Parameters.PreviewSampler = Sampler;
				Parameters.PreviewSettings = CommandList.CreateUniformBufferRange(&Settings, sizeof(Settings));
			});
	}

	auto RenderTextureCubePreview(FRHICommandListImmediate& Commands, FRHITexture* Cube,
		uint32 Width, uint32 Height, FVector3f Forward, FVector3f Right, FVector3f Up, float TanHalfFov, FTextureRHIRef Target) -> FTextureRHIRef
	{
		if (!Cube || Cube->GetDimension() != ETextureDimension::TextureCube || !Width || !Height) return {};
		const FVector2f InvSize(1.f / Width, 1.f / Height);
		const std::array<FVector4f, 3> Basis{
			FVector4f(Right * (TanHalfFov * (float(Width) / Height)), InvSize.x),
			FVector4f(Up * -TanHalfFov, InvSize.y), FVector4f(Forward, 0.f)};
		const auto SceneColor = DrawPreviewPass(Commands, GCubePreviewState, "TextureCubePreview",
			Width, Height, EPixelFormat::RGBA16_FLOAT, {}, 0, 0, float(Width), float(Height),
			[&](auto& Parameters, const FSamplerRHIRef& Sampler) {
				Parameters.PreviewCube = Cube;
				Parameters.PreviewSampler = Sampler;
				Parameters.CubeView = Commands.CreateUniformBufferRange(Basis.data(), sizeof(Basis));
			});
		if (!SceneColor) return {};
		// Match the scene preview's unit exposure, disabled bloom and full-frame FXAA.
		const std::array<FVector4f, 3> View{
			FVector4f(InvSize, 1.f, 0.f), FVector4f(0.f), FVector4f(0.f, 0.f, 1.f, 1.f)};
		return DrawPreviewPass(Commands, GCubeDisplayState, "TextureCubePreviewDisplay",
			Width, Height, EPixelFormat::SRGBA8_UNORM, Target, 0, 0, float(Width), float(Height),
			[&](auto& Parameters, const FSamplerRHIRef& Sampler) {
				Parameters.SceneColor = SceneColor;
				Parameters.Bloom = SceneColor;
				Parameters.SceneColorSampler = Sampler;
				Parameters.View = Commands.CreateUniformBufferRange(View.data(), sizeof(View));
			});
	}

	FTexturePreview::~FTexturePreview()
	{
		Release();
	}

	auto FTexturePreview::UploadPixels(EPixelFormat Format, uint32 Width, uint32 Height, uint32 RowPitch,
		FByteView Pixels) -> void
	{
		Release();

		if (!GDynamicRHI || Pixels.empty() || Width == 0 || Height == 0) return;

		// Capture a snapshot of the pixel data for the render command.
		const FPixelFormatLayout Layout = GetPixelFormatLayout(Format, Width, Height);
		if (Layout.DataSize == 0 || Layout.DataSize > Pixels.size()) return;
		const size_t PixelCount = static_cast<size_t>(Layout.DataSize);
		auto PixelSnapshot = std::make_shared<FByteBuffer>(
			Pixels.begin(), Pixels.begin() + static_cast<ptrdiff_t>(PixelCount));

		FTextureRHIRef NewTexture;
		ENQUEUE_RENDER_COMMAND(UploadTexturePreview)([&NewTexture, Format, Width, Height, RowPitch, PixelSnapshot](FRHICommandListImmediate& CommandList) {
			FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D("TexturePreview", Width, Height, Format);
			Desc.AddFlags(ETextureCreateFlags::ShaderResource);
			NewTexture = GDynamicRHI->RHICreateTexture(CommandList, Desc);
			if (NewTexture)
			{
				const FUpdateTextureRegion2D Region(0, 0, 0, 0, Width, Height);
				CommandList.UpdateTexture2D(NewTexture, 0, 0, Region, RowPitch, *PixelSnapshot);
				CommandList.TransitionTextures(std::array{FRHITextureTransition{
					NewTexture, {ERHITextureAspect::Color, 0, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
			}
		});
		FlushRenderingCommands();

		if (!NewTexture) return;

		UploadedTexture = std::move(NewTexture);
		PreviewWidth = Width;
		PreviewHeight = Height;
		RefreshDisplayTexture();
	}

	auto FTexturePreview::Upload(
		const FTexturePlatformData& Platform,
		uint32 MipIndex,
		FTexturePreviewOptions Options
	) -> void
	{
		if (!Platform.IsValid() || MipIndex >= Platform.Mips.size()) return;
		DisplayOptions = Options;
		const FTexture2DMipData& Mip = Platform.Mips[MipIndex];
		UploadPixels(Platform.PixelFormat, Mip.Width, Mip.Height, Mip.RowPitch, Mip.Pixels);
	}

	auto FTexturePreview::UploadSource(
		Image::FImageView Source,
		FTexturePreviewOptions Options
	) -> void
	{
		if (!Source.IsValid() || Source.GetInfo().Depth != 1 || Source.GetInfo().SliceCount != 1) return;
		if (Source.GetInfo().Format == Image::ERawImageFormat::G8 || Source.GetInfo().Format == Image::ERawImageFormat::G16)
		{
			auto Expanded = Image::ConvertImage(Source, Image::ERawImageFormat::RGBA8, Source.GetInfo().GammaSpace);
			if (!Expanded) return;
			Source = Expanded->GetView();
		}
		if (Source.GetInfo().Format != Image::ERawImageFormat::RGBA8) return;
		DisplayOptions = Options;
		UploadPixels(EPixelFormat::RGBA8_UNORM, Source.GetInfo().Width,
			Source.GetInfo().Height, Source.GetInfo().Width * 4, Source.GetPixels());
	}

	auto FTexturePreview::UploadRGBA8(uint32 Width, uint32 Height,
		FByteView Pixels, FTexturePreviewOptions Options) -> void
	{
		if (Width == 0 || Height == 0
			|| Pixels.size() != static_cast<uint64>(Width) * Height * 4) return;
		DisplayOptions = Options;
		UploadPixels(EPixelFormat::RGBA8_UNORM, Width, Height, Width * 4, Pixels);
	}

	auto FTexturePreview::SetOptions(FTexturePreviewOptions Options) -> void
	{
		if (DisplayOptions == Options) return;
		DisplayOptions = Options;
		RefreshDisplayTexture();
	}

	auto FTexturePreview::SetTexture(FTextureRHIRef Texture, uint32 Width, uint32 Height,
		FTexturePreviewOptions Options) -> void
	{
		if (UploadedTexture == Texture && PreviewWidth == Width && PreviewHeight == Height
			&& DisplayOptions == Options)
		{
			if (!DisplayTexture) RefreshDisplayTexture();
			return;
		}
		Release();
		UploadedTexture = std::move(Texture);
		PreviewWidth = Width;
		PreviewHeight = Height;
		DisplayOptions = Options;
		RefreshDisplayTexture();
	}

	auto FTexturePreview::RefreshDisplayTexture() -> void
	{
		UnregisterDisplayTexture();
		if (!UploadedTexture || !Mona::GetActiveUIBackend()) return;
		FTextureRHIRef Output;
		const auto Input = UploadedTexture;
		const auto Options = DisplayOptions;
		const uint32 Width = PreviewWidth, Height = PreviewHeight;
		ENQUEUE_RENDER_COMMAND(RenderTexturePreview)(
			[&Output, Input, Width, Height, Options](FRHICommandListImmediate& Commands) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Output = RenderTexturePreview(Commands, Input, Width, Height, Options);
			});
		FlushRenderingCommands();
		DisplayTexture = std::move(Output);
		if (DisplayTexture)
		{
			RegisteredBackend = Mona::GetActiveUIBackend();
			RegisteredBackend->RegisterTexture(DisplayTexture);
		}
	}

	auto FTexturePreview::UnregisterDisplayTexture() -> void
	{
		if (DisplayTexture && RegisteredBackend && RegisteredBackend == Mona::GetActiveUIBackend())
			RegisteredBackend->UnregisterTexture(DisplayTexture);
		RegisteredBackend = nullptr;
		DisplayTexture = nullptr;
	}

	auto FTexturePreview::Release() -> void
	{
		UnregisterDisplayTexture();
		UploadedTexture = nullptr;
		PreviewWidth = 0;
		PreviewHeight = 0;
	}

	auto FTexturePreview::ReleaseSharedResources() -> void
	{
		if (!GDynamicRHI)
		{
			GTexturePreviewRendererState = {};
			GCubePreviewState = {};
			GCubeDisplayState = {};
			return;
		}

		ENQUEUE_RENDER_COMMAND(ReleaseTexturePreviewSharedResources)(
			[](FRHICommandListImmediate&) {
				GTexturePreviewRendererState = {};
				GCubePreviewState = {};
				GCubeDisplayState = {};
			});
		FlushRenderingCommands();
	}
}
