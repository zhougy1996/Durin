#include "Shader/ShaderMapPreparation.h"
#include "Shader/ShaderData.h"
#include "ImGuiRHIImpl.h"
#include "Rendering/ViewportPresentation.h"
#include "Rendering/MonaReview.h"
#include "ImGuiRHIDrawState.h"
#include "ImGuiRHIBufferCapacity.h"
#include "Profiling/Profiling.h"

#include "ImGuiRHIViewportData.h"

#include "Application/MonaApplication.h"
#include "CoreGlobals.h"
#include "ImGuiMonaImpl.h"
#include "RHI.h"
#include "Rendering/MonaRenderer.h"
#include "RenderingThread.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderCompilerCore.h"
#include "RHITransition.h"
#include "Widgets/MWindow.h"

namespace Durin::MonaImGui
{
	static auto MakeImGuiRenderTargetLayout(
		EPixelFormat TargetFormat) -> FRHIRenderTargetLayout
	{
		FRHIRenderTargetLayout Layout;
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget.Format = TargetFormat;
		return Layout;
	}

	// Declares the vertex shader used for ImGui draw lists.
	class FImGuiVertexShader : public FShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FImGuiVertexShader)
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Projection);
		END_SHADER_PARAMETERS();

		DURIN_DECLARE_SHADER(FImGuiVertexShader, FShader, "/Engine/ImGui", EShaderFrequency::Vertex, "VertexMain");
	};

	// Declares the fragment shader used for ImGui draw lists.
	class FImGuiFragmentShader : public FShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FImGuiFragmentShader)
			SHADER_PARAMETER_TEXTURE(FontTexture);
			SHADER_PARAMETER_SAMPLER(FontSampler);
		END_SHADER_PARAMETERS();

		DURIN_DECLARE_SHADER(FImGuiFragmentShader, FShader, "/Engine/ImGui", EShaderFrequency::Fragment, "FragmentMain");
	};

	const FShaderProgramRegistration GImGuiShaderProgram(
		"MonaImGui", "MonaImGui.Main",
		EShaderRequestEligibility::EditorOnly,
		{&FImGuiVertexShader::StaticType(), &FImGuiFragmentShader::StaticType()});

	// Groups render-thread backend state to preserve deterministic static initialization.
	struct FImGuiRHIImplRT_BackendState
	{
		std::shared_ptr<FShaderMapBase> ShaderMap;
		TShaderRef<FImGuiVertexShader> VertexShader;
		TShaderRef<FImGuiFragmentShader> FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		std::unordered_map<EPixelFormat, FGraphicsPipelineStateRHIRef>
			PipelineStates;

		FSamplerRHIRef LinearSampler;
	};

	static FImGuiRHIImplRT_BackendState GBackendState;

	// Carries the orthographic transform consumed by the ImGui vertex shader.
	struct FImGuiRHIImpl_ConstantBufferData
	{
		FVector2f Scale;
		FVector2f Translation;
	};

	// Retains an RHI texture while it is registered with ImGui.
	struct FImGuiRHIImpl_Texture
	{
		FTextureRHIRef Texture;
		std::shared_ptr<FViewportOutputReceipt> Receipt;
	};

	auto FImGuiRHIImpl_WindowRenderBuffers::Clear() -> void
	{
		for (FImGuiRHIImpl_FrameRenderBuffers& Buffers : FrameRenderBuffers)
		{
			Buffers.VertexBuffer = nullptr;
			Buffers.IndexBuffer = nullptr;
		}
	}

	static std::unordered_map<const FRHITexture*, FImGuiRHIImpl_Texture> GRegisteredTextures;
	static std::vector<FImGuiRHIImpl_Texture> GTexturesPendingRetirement;

	static auto UnregisterTextureImpl(FRHITexture* InTexture) -> void
	{
		const auto It = GRegisteredTextures.find(InTexture);
		if (It == GRegisteredTextures.end())
		{
			return;
		}

		GTexturesPendingRetirement.push_back(std::move(It->second));
		GRegisteredTextures.erase(It);
	}

	static auto SnapshotViewportDrawData(ImGuiViewport* Viewport, ImDrawData* DrawData) -> ImDrawData*
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.SnapshotDrawData");
		auto* ViewportData = GetRendererViewportData(Viewport);
		check(ViewportData != nullptr);

		const uint32 SnapshotIndex = ViewportData->NextSnapshotIndex;
		ImDrawDataSnapshot& Snapshot = ViewportData->DrawDataSnapshots[SnapshotIndex];
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("viewport={} lists={} vertices={} indices={}", Viewport->ID,
			DrawData->CmdListsCount, DrawData->TotalVtxCount, DrawData->TotalIdxCount));
		Snapshot.SnapUsingSwap(DrawData, FTime::Seconds());
		ViewportData->NextSnapshotIndex = (SnapshotIndex + 1) % ViewportData->DrawDataSnapshots.size();
		return &Snapshot.DrawData;
	}

	static auto RenderViewport(ImGuiViewport* Viewport, ImDrawData* DrawData, FImGuiRHIImpl_RendererViewportData& ViewportData, bool bPresent) -> void
	{
		if (DrawData == nullptr)
		{
			ViewportData.ViewportRHI = nullptr;
			return;
		}

		auto& App = Mona::FMonaApplication::Get();
		Mona::FMonaRenderer* Renderer = App.GetRenderer();
		const std::shared_ptr<MWindow> Window = ImGuiMonaImpl_GetViewportWindow(Viewport);
		if (Renderer == nullptr || Window == nullptr || Window->IsRetainedSurface() || Window->IsMinimized())
		{
			ViewportData.ViewportRHI = nullptr;
			return;
		}

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.PrepareViewport");
			ViewportData.ViewportRHI = Renderer->PrepareViewportForDraw(*Window);
		}
		if (ViewportData.ViewportRHI == nullptr)
		{
			return;
		}

		ImDrawData* SnapshotDrawData = SnapshotViewportDrawData(Viewport, DrawData);
		if (SnapshotDrawData == nullptr)
		{
			return;
		}

		ImGuiRHIImpl_RenderDrawData(ViewportData.ViewportRHI, SnapshotDrawData, &ViewportData.RenderBuffers, bPresent);
	}

	static auto ResizeViewportToMatchWindow(ImGuiViewport* Viewport, ImVec2 Size) -> void
	{
		auto& App = Mona::FMonaApplication::Get();
		Mona::FMonaRenderer* Renderer = App.GetRenderer();
		const std::shared_ptr<MWindow> Window = ImGuiMonaImpl_GetViewportWindow(Viewport);
		if (Renderer == nullptr || Window == nullptr)
		{
			return;
		}

		uint32 Width;
		uint32 Height;
		if (const std::shared_ptr<FGenericWindow> NativeWindow = Window->GetNativeWindow())
		{
			const FIntPoint ViewportSize = NativeWindow->GetViewportSize();
			Width = static_cast<uint32>(FMath::Max(8, ViewportSize.x));
			Height = static_cast<uint32>(FMath::Max(8, ViewportSize.y));
		}
		else
		{
			Width = static_cast<uint32>(FMath::Max(8.0f, Size.x));
			Height = static_cast<uint32>(FMath::Max(8.0f, Size.y));
		}
		Renderer->RequestResize(Window, Width, Height);
	}

	static auto ImGuiRHIImpl_RendererCreateWindow(ImGuiViewport* Viewport) -> void
	{
		CreateRendererViewportData(Viewport);

		auto& App = Mona::FMonaApplication::Get();
		Mona::FMonaRenderer* Renderer = App.GetRenderer();
		const std::shared_ptr<MWindow> Window = ImGuiMonaImpl_GetViewportWindow(Viewport);
		if (Renderer != nullptr && Window != nullptr)
		{
			Renderer->CreateViewport(Window);
		}
	}

	static auto ImGuiRHIImpl_RendererDestroyWindow(ImGuiViewport* Viewport) -> void
	{
		DestroyRendererViewportData(Viewport);
	}

	static auto ImGuiRHIImpl_RendererSetWindowSize(ImGuiViewport* Viewport, ImVec2 Size) -> void
	{
		ResizeViewportToMatchWindow(Viewport, Size);
	}

	static auto ImGuiRHIImpl_RendererRenderWindow(ImGuiViewport* Viewport, void* RenderArg) -> void
	{
		auto* ViewportData = GetRendererViewportData(Viewport);
		check(ViewportData != nullptr);
		RenderViewport(Viewport, Viewport->DrawData, *ViewportData, false);
	}

	static auto ImGuiRHIImpl_RendererSwapBuffers(ImGuiViewport* Viewport, void* RenderArg) -> void
	{
		auto* ViewportData = GetRendererViewportData(Viewport);
		check(ViewportData != nullptr);
		if (ViewportData->ViewportRHI != nullptr)
		{
			ImGuiRHIImpl_PresentViewport(ViewportData->ViewportRHI, ViewportData->RenderBuffers);
		}
	}

	static auto ImGuiRHIImpl_CreateFontAtlasTexture() -> void
	{
		ENQUEUE_RENDER_COMMAND(CreateImGuiFontAtlas)([](FRHICommandListImmediate& CommandList) {
			FRHISamplerDesc SamplerCreateDesc = FRHISamplerDesc::LinearClamp();
			GBackendState.LinearSampler = RHICreateSampler(SamplerCreateDesc);
		});
	}

	static auto ImGuiRHIImpl_CreateMainPipeline()
	{
		FShaderCompileOptions CompileOptions(GetRuntimeShaderTarget());
		FShaderType& VertexShaderType = FImGuiVertexShader::StaticType();
		FShaderType& FragmentShaderType = FImGuiFragmentShader::StaticType();
		std::array<const FShaderType*, 2> ShaderTypes = {&VertexShaderType, &FragmentShaderType};
		std::shared_ptr<FShaderMapBase> ShaderMap = std::make_shared<FShaderMapBase>();
		FShaderCompletion ErrorMessage;
		if (!(ErrorMessage = InitializeShaderMapFromTypesSync(*ShaderMap, ShaderTypes, CompileOptions)))
		{
			if (ErrorMessage.Status == EShaderBuildStatus::Error) DURIN_ERROR("Failed to initialize ImGui shader map: {}", std::string(ErrorMessage.Error));
			return;
		}

		auto* VertexShader = static_cast<FImGuiVertexShader*>(ShaderMap->GetShader(&VertexShaderType));
		auto* FragmentShader = static_cast<FImGuiFragmentShader*>(ShaderMap->GetShader(&FragmentShaderType));
		check(VertexShader);
		check(FragmentShader);

		GBackendState.ShaderMap = ShaderMap;
		GBackendState.VertexShader = TShaderRef<FImGuiVertexShader>(VertexShader, ShaderMap.get());
		GBackendState.FragmentShader = TShaderRef<FImGuiFragmentShader>(FragmentShader, ShaderMap.get());

		ENQUEUE_RENDER_COMMAND(CreateImGuiMainPipeline)([](FRHICommandListImmediate& CommandList) {
			FVertexDeclarationElementList VertexDeclElements;
			constexpr uint32 VertexStride = sizeof(ImDrawVert);
			VertexDeclElements[0] = FVertexElement(0, offsetof(ImDrawVert, pos), EVertexElementType::Float2, 0, VertexStride);
			VertexDeclElements[1] = FVertexElement(0, offsetof(ImDrawVert, uv), EVertexElementType::Float2, 1, VertexStride);
			VertexDeclElements[2] = FVertexElement(0, offsetof(ImDrawVert, col), EVertexElementType::UByte4N, 2, VertexStride);
			GBackendState.VertexDeclaration = GDynamicRHI->RHICreateVertexDeclaration(VertexDeclElements);
		});
	}

	static auto ImGuiRHIImplRT_GetPipeline(
		EPixelFormat TargetFormat) -> FGraphicsPipelineStateRHIRef
	{
		check(IsInRenderingThread());
		if (const auto It = GBackendState.PipelineStates.find(TargetFormat);
			It != GBackendState.PipelineStates.end())
			return It->second;
		if (!GBackendState.VertexDeclaration
			|| !GBackendState.VertexShader || !GBackendState.FragmentShader)
			return nullptr;

		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			MakeImGuiRenderTargetLayout(TargetFormat);
		Initializer.BoundShaders.VertexShader =
			GBackendState.VertexShader.GetRHIShader();
		Initializer.BoundShaders.FragmentShader =
			GBackendState.FragmentShader.GetRHIShader();
		Initializer.VertexDeclaration = GBackendState.VertexDeclaration;
		Initializer.BlendState = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout =
			GBackendState.ShaderMap->GetMergedPipelineLayout();
		const std::string PipelineName = std::format(
			"ImGuiMainPipeline_{}", GetPixelFormatInfo(TargetFormat).Name);
		FGraphicsPipelineStateRHIRef Pipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				FName(PipelineName), Initializer);
		if (Pipeline)
			GBackendState.PipelineStates.emplace(TargetFormat, Pipeline);
		return Pipeline;
	}

	static auto ImGuiRHIImpl_CreateRHIResources()
	{
		ENQUEUE_RENDER_COMMAND(SwitchPipeline)([](FRHICommandListImmediate& CommandList) {
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
		});
		ImGuiRHIImpl_CreateMainPipeline();
		ImGuiRHIImpl_CreateFontAtlasTexture();
	}

	static auto ImGuiRHIImpl_DestroyTexture(ImTextureData* InTex) -> void
	{
		if (InTex->BackendUserData)
		{
			const auto* BackendTexture = static_cast<FImGuiRHIImpl_Texture*>(InTex->BackendUserData);
			delete BackendTexture;
			InTex->BackendUserData = nullptr;
			InTex->SetTexID(ImTextureID_Invalid);
			InTex->SetStatus(ImTextureStatus_Destroyed);
		}
	}

	static auto ImGuiRHIImpl_DestroyRHIResources() -> void
	{
		ImGui::GetIO().Fonts->SetTexID(ImTextureID_Invalid);

		for (ImTextureData* Tex : ImGui::GetPlatformIO().Textures)
		{
			ImGuiRHIImpl_DestroyTexture(Tex);
		}

		ENQUEUE_RENDER_COMMAND(CreateImGuiMainPipeline)([](FRHICommandListImmediate& CommandList) {
			GBackendState.ShaderMap.reset();
			GBackendState.VertexShader = {};
			GBackendState.FragmentShader = {};
			GBackendState.VertexDeclaration = nullptr;
			GBackendState.PipelineStates.clear();
			GBackendState.LinearSampler = nullptr;
		});
	}

	auto ImGuiRHIImpl_Init() -> void
	{
		check(GDynamicRHI);
		ImGuiIO& IO = ImGui::GetIO();
		IMGUI_CHECKVERSION();

		IO.BackendRendererUserData = GDynamicRHI;
		IO.BackendRendererName = "DurinRHI";
		IO.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset; // We can honor the ImDrawCmd::VtxOffset field, allowing for large meshes.
		IO.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;  // We can honor ImGuiPlatformIO::Textures[] requests during render.
		IO.BackendFlags |= ImGuiBackendFlags_RendererHasViewports;

		ImGuiPlatformIO& PlatformIO = ImGui::GetPlatformIO();
		PlatformIO.Renderer_CreateWindow = ImGuiRHIImpl_RendererCreateWindow;
		PlatformIO.Renderer_DestroyWindow = ImGuiRHIImpl_RendererDestroyWindow;
		PlatformIO.Renderer_SetWindowSize = ImGuiRHIImpl_RendererSetWindowSize;
		PlatformIO.Renderer_RenderWindow = ImGuiRHIImpl_RendererRenderWindow;
		PlatformIO.Renderer_SwapBuffers = ImGuiRHIImpl_RendererSwapBuffers;

		ImGuiRHIImpl_CreateRHIResources();
	}

	auto ImGuiRHIImpl_Shutdown() -> void
	{
		if (ImGuiViewport* MainViewport = ImGui::GetMainViewport())
		{
			DestroyRendererViewportData(MainViewport);
		}

		ImGuiRHIImpl_DestroyRHIResources();

		ImGuiIO& IO = ImGui::GetIO();
		IO.BackendRendererUserData = nullptr;
		IO.BackendRendererName = nullptr;
		IO.BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasViewports);

		ImGui::GetPlatformIO().ClearRendererHandlers();

		GRegisteredTextures.clear();
		GTexturesPendingRetirement.clear();
		FlushRenderingCommands();
	}

	auto ImGuiRHIImpl_RetireUnregisteredTextures() -> void
	{
		if (GTexturesPendingRetirement.empty()) return;

		// Draw snapshots store texture IDs as raw pointers. Transfer their final
		// registration references past every main and platform viewport draw
		// queued for this frame instead of guessing from a fixed frame delay.
		std::vector<FImGuiRHIImpl_Texture> RetiredTextures;
		RetiredTextures.swap(GTexturesPendingRetirement);
		ENQUEUE_RENDER_COMMAND(RetireImGuiTextures)(
			[RetiredTextures = std::move(RetiredTextures)](
				FRHICommandListImmediate&) mutable {
				RetiredTextures.clear();
			});
	}

	auto ImGuiRHIImpl_RegisterTexture(const FTextureRHIRef& Texture) -> void
	{
		if (Texture == nullptr)
		{
			return;
		}

		GRegisteredTextures[Texture.GetReference()].Texture = Texture;
	}

	auto ImGuiRHIImpl_UnregisterTexture(FRHITexture* InRHITexture) -> void
	{
		UnregisterTextureImpl(InRHITexture);
	}

	auto ImGuiRHIImpl_ObserveTexturePresentation(const FRHITexture* Texture, std::shared_ptr<FViewportOutputReceipt> Receipt) -> void
	{
		if (const auto It = GRegisteredTextures.find(Texture); It != GRegisteredTextures.end()) It->second.Receipt = std::move(Receipt);
	}

	auto ImGuiRHIImpl_GetTextureID(const FRHITexture* InRHITexture) -> ImTextureID
	{
		return GRegisteredTextures.contains(InRHITexture) ? reinterpret_cast<ImTextureID>(InRHITexture) : ImTextureID_Invalid;
	}

	auto ImGuiRHIImpl_EnsureMainViewportData(ImGuiViewport* Viewport) -> void
	{
		CreateRendererViewportData(Viewport);
	}

	auto ImGuiRHIImpl_RenderMainViewport(ImGuiViewport* Viewport) -> void
	{
		if (Viewport == nullptr)
		{
			return;
		}

		auto* ViewportData = GetRendererViewportData(Viewport);
		check(ViewportData != nullptr);
		// The main viewport is skipped by UpdatePlatformWindows() (index 0),
		// so its swapchain must be resized here.
		ResizeViewportToMatchWindow(Viewport, Viewport->Size);
		RenderViewport(Viewport, Viewport->DrawData, *ViewportData, true);
	}

	static auto ImGuiRHIImplRT_UpdateBuffers(FRHICommandListImmediate& CommandList, const ImDrawData* DrawData, FImGuiRHIImpl_FrameRenderBuffers& RenderBuffers) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.UpdateBuffers");
		check(IsInRenderingThread());

		if (DrawData->TotalVtxCount <= 0) return;

		const uint64 VertexBytes = static_cast<uint64>(DrawData->TotalVtxCount) * sizeof(ImDrawVert);
		const uint64 IndexBytes = static_cast<uint64>(DrawData->TotalIdxCount) * sizeof(ImDrawIdx);
		require(VertexBytes <= std::numeric_limits<uint32>::max() && IndexBytes <= std::numeric_limits<uint32>::max());
		const uint32 RequiredVertexBufferSize = static_cast<uint32>(VertexBytes);
		const uint32 RequiredIndexBufferSize = static_cast<uint32>(IndexBytes);
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("vertexBytes={} indexBytes={} vertexCapacity={} indexCapacity={}",
			RequiredVertexBufferSize, RequiredIndexBufferSize,
			RenderBuffers.VertexBuffer ? RenderBuffers.VertexBuffer->GetSize() : 0,
			RenderBuffers.IndexBuffer ? RenderBuffers.IndexBuffer->GetSize() : 0));

		if (RenderBuffers.VertexBuffer == nullptr || RenderBuffers.VertexBuffer->GetSize() < RequiredVertexBufferSize)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.GrowVertexBuffer");
			const uint32 Capacity = ComputeImGuiBufferCapacity(
				RenderBuffers.VertexBuffer ? RenderBuffers.VertexBuffer->GetSize() : 0,
				RequiredVertexBufferSize, 64 * 1024, sizeof(ImDrawVert));
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("requiredBytes={} capacityBytes={}", RequiredVertexBufferSize, Capacity));
			FRHIBufferCreateDesc VertexBufferCreateDesc = FRHIBufferCreateDesc::CreateVertex("ImGuiVertexBuffer", Capacity);
			VertexBufferCreateDesc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			RenderBuffers.VertexBuffer = GDynamicRHI->RHICreateBuffer(CommandList, VertexBufferCreateDesc);
		}
		if (RenderBuffers.IndexBuffer == nullptr || RenderBuffers.IndexBuffer->GetSize() < RequiredIndexBufferSize)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.GrowIndexBuffer");
			const uint32 Capacity = ComputeImGuiBufferCapacity(
				RenderBuffers.IndexBuffer ? RenderBuffers.IndexBuffer->GetSize() : 0,
				RequiredIndexBufferSize, 16 * 1024, sizeof(ImDrawIdx));
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("requiredBytes={} capacityBytes={}", RequiredIndexBufferSize, Capacity));
			FRHIBufferCreateDesc IndexBufferCreateDesc = FRHIBufferCreateDesc::CreateIndex("ImGuiIndexBuffer", Capacity, sizeof(ImDrawIdx));
			IndexBufferCreateDesc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			RenderBuffers.IndexBuffer = GDynamicRHI->RHICreateBuffer(CommandList, IndexBufferCreateDesc);
		}

		void* VertexBufferData = nullptr;
		void* IndexBufferData = nullptr;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.LockBuffers");
			VertexBufferData = GDynamicRHI->RHILockBuffer(CommandList, RenderBuffers.VertexBuffer, 0, RequiredVertexBufferSize, EResourceLockMode::WriteOnlyDiscard);
			IndexBufferData = GDynamicRHI->RHILockBuffer(CommandList, RenderBuffers.IndexBuffer, 0, RequiredIndexBufferSize, EResourceLockMode::WriteOnlyDiscard);
		}

		auto VertexBufferDst = static_cast<ImDrawVert*>(VertexBufferData);
		auto IndexBufferDst = static_cast<ImDrawIdx*>(IndexBufferData);

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.CopyBuffers");
			for (const ImDrawList* DrawList : DrawData->CmdLists)
			{
				memcpy(VertexBufferDst, DrawList->VtxBuffer.Data, DrawList->VtxBuffer.Size * sizeof(ImDrawVert));
				memcpy(IndexBufferDst, DrawList->IdxBuffer.Data, DrawList->IdxBuffer.Size * sizeof(ImDrawIdx));
				VertexBufferDst += DrawList->VtxBuffer.Size;
				IndexBufferDst += DrawList->IdxBuffer.Size;
			}
		}

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.UnlockBuffers");
			GDynamicRHI->RHIUnlockBuffer(CommandList, RenderBuffers.VertexBuffer);
			GDynamicRHI->RHIUnlockBuffer(CommandList, RenderBuffers.IndexBuffer);
			const std::array BufferTransitions{
				FRHITransitionInfo::Whole(RenderBuffers.VertexBuffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead),
				FRHITransitionInfo::Whole(RenderBuffers.IndexBuffer, ERHIAccess::Discard, ERHIAccess::IndexBufferRead)};
			CommandList.Transition(BufferTransitions);
		}

	}

	static auto ImGuiRHIImpl_UpdateTexture(ImTextureData* InTex) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.UpdateTexture");
		if (InTex->Status == ImTextureStatus_WantCreate)
		{
			check(InTex->TexID == ImTextureID_Invalid && InTex->BackendUserData == nullptr);
			check(InTex->Format == ImTextureFormat_RGBA32 || InTex->Format == ImTextureFormat_Alpha8);

			auto* BackendTexture = new FImGuiRHIImpl_Texture();
			const EPixelFormat TextureFormat = (InTex->Format == ImTextureFormat_Alpha8) ? EPixelFormat::R8_UNORM : EPixelFormat::RGBA8_UNORM;
			ENQUEUE_RENDER_COMMAND(ImGuiImpl_CreateTexture)([BackendTexture, Width = InTex->Width, Height = InTex->Height, TextureFormat](FRHICommandListImmediate& CommandList) {
				FRHITextureCreateDesc TextureCreateDesc = FRHITextureCreateDesc::Create2D("ImGuiCreatedTexture", Width, Height, TextureFormat);
				TextureCreateDesc.Flags = ETextureCreateFlags::ShaderResource |
					ETextureCreateFlags::DestinationCopy;
				BackendTexture->Texture = RHICreateTexture(TextureCreateDesc);
			});
			InTex->BackendUserData = BackendTexture;
		}

		if (InTex->Status == ImTextureStatus_WantCreate)
		{
			auto* BackendTexture = static_cast<FImGuiRHIImpl_Texture*>(InTex->BackendUserData);
			FUpdateTextureRegion2D UpdateRegion(0, 0, 0, 0, InTex->Width, InTex->Height);
			const uint32 SourcePitch = static_cast<uint32>(InTex->GetPitch());
			const std::span TexPixels{
				reinterpret_cast<const std::byte*>(InTex->Pixels),
				static_cast<size_t>(SourcePitch) * InTex->Height};

			ENQUEUE_RENDER_COMMAND(ImGuiImpl_UpdateTexture)([=](FRHICommandListImmediate& CommandList) {
				CommandList.UpdateTexture2D(BackendTexture->Texture, 0, 0, UpdateRegion, SourcePitch, TexPixels);
				CommandList.Transition({BackendTexture->Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			});

			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.WaitTextureUpload");
				FlushRenderingCommands();
			}
			InTex->SetTexID(reinterpret_cast<ImTextureID>(BackendTexture->Texture.GetReference()));
			InTex->SetStatus(ImTextureStatus_OK);
		}

		if (InTex->Status == ImTextureStatus_WantUpdates)
		{
			auto* BackendTexture = static_cast<FImGuiRHIImpl_Texture*>(InTex->BackendUserData);
			const uint32 SourcePitch = static_cast<uint32>(InTex->GetPitch());
			const FByteView UpdatePixels{
				reinterpret_cast<const std::byte*>(InTex->Pixels),
				static_cast<size_t>(SourcePitch) * InTex->Height};
			std::vector<ImTextureRect> Updates;
			if (InTex->Updates.Size > 0)
				Updates.assign(InTex->Updates.begin(), InTex->Updates.end());
			ENQUEUE_RENDER_COMMAND(ImGuiImpl_UpdateTextureRegions)([
				Texture = BackendTexture->Texture, SourcePitch, UpdatePixels, Updates = std::move(Updates)](
				FRHICommandListImmediate& CommandList) {
				bool bUploaded = false;
				for (const auto& Rect : Updates)
				{
					if (Rect.w <= 0 || Rect.h <= 0) continue;
					const FUpdateTextureRegion2D Region(Rect.x, Rect.y, Rect.x, Rect.y, Rect.w, Rect.h);
					CommandList.UpdateTexture2D(Texture, 0, 0, Region, SourcePitch, UpdatePixels);
					bUploaded = true;
				}
				if (bUploaded)
				{
					CommandList.Transition({Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
				}
			});

			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.WaitTextureUpload");
				FlushRenderingCommands();
			}
			InTex->SetStatus(ImTextureStatus_OK);
		}

		if (InTex->Status == ImTextureStatus_WantDestroy)
		{
			// Draw-data snapshots may still be queued on the render thread. Keep the
			// indirection valid until every in-flight frame that can reference it has completed.
			if (InTex->UnusedFrames >= FrameInFlight)
			{
				ImGuiRHIImpl_DestroyTexture(InTex);
			}
		}
	}

	static auto ImGuiRHIImplRT_CreateProjectionUniform(FRHICommandListImmediate& CommandList, const ImDrawData* DrawData) -> FRHIUniformBufferRange
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.ProjectionUniform");
		FImGuiRHIImpl_ConstantBufferData ProjectionData;
		ProjectionData.Scale.x = 2.0f / DrawData->DisplaySize.x;
		ProjectionData.Scale.y = 2.0f / DrawData->DisplaySize.y;
		ProjectionData.Translation.x = -1.0f - DrawData->DisplayPos.x * ProjectionData.Scale.x;
		ProjectionData.Translation.y = -1.0f - DrawData->DisplayPos.y * ProjectionData.Scale.y;
		return CommandList.CreateUniformBufferRange(&ProjectionData, sizeof(ProjectionData));
	}

	static auto ImGuiRHIImplRT_SetupRenderState(
		FRHICommandListImmediate& CommandList,
		const ImDrawData* DrawData,
		FImGuiRHIImpl_FrameRenderBuffers& RenderBuffers,
		FRHIUniformBufferRange ProjectionUniform,
		const FGraphicsPipelineStateRHIRef& PipelineState
	) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.SetupRenderState");
		const int32 FrameBufferWidth = static_cast<int32>(DrawData->DisplaySize.x * DrawData->FramebufferScale.x);
		const int32 FrameBufferHeight = static_cast<int32>(DrawData->DisplaySize.y * DrawData->FramebufferScale.y);

		CommandList.SetGraphicsPipelineState(*PipelineState);

		FImGuiVertexShader::FParameters VertexShaderParameters;
		VertexShaderParameters.Projection = ProjectionUniform;
		SetShaderParameters(CommandList, GBackendState.VertexShader, VertexShaderParameters);

		CommandList.SetViewport(0.0f, 0.0f, 0.0f, FrameBufferWidth, FrameBufferHeight, 1.0f);
		CommandList.BindVertexBuffer(0, RenderBuffers.VertexBuffer, 0);
		CommandList.BindIndexBuffer(RenderBuffers.IndexBuffer, 0);

		// Reset to a full-frame scissor so the next draw command starts from known state.
		CommandList.SetScissor(0.0f, 0.0f, FrameBufferWidth, FrameBufferHeight);
	}

	using FOutputObservers = std::unordered_map<const FRHITexture*, std::shared_ptr<FViewportOutputReceipt>>;
	static auto ImGuiRHIImplRT_RenderDrawData(
		FRHICommandListImmediate& CommandList,
		FRHITexture* InTargetFrameBuffer,
		const ImDrawData* DrawData,
		FImGuiRHIImpl_FrameRenderBuffers& RenderBuffers,
		const FClearValueBinding& ClearValue,
		const FGraphicsPipelineStateRHIRef& PipelineState,
		const FOutputObservers& Observers, FConsumedViewportOutputs& Consumed, Mona::Review::FSample* Sample
	) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.RenderDrawData");
		check(IsInRenderingThread());
		const ImVec2 ClipOff = DrawData->DisplayPos;
		const ImVec2 ClipScale = DrawData->FramebufferScale;

		int FrameBufferWidth = static_cast<int>(DrawData->DisplaySize.x * DrawData->FramebufferScale.x);
		int FrameBufferHeight = static_cast<int>(DrawData->DisplaySize.y * DrawData->FramebufferScale.y);
		if (FrameBufferWidth <= 0 || FrameBufferHeight <= 0)
			return;

		// Update vertex/index buffers
		const double Start = Mona::Review::Now();
		ImGuiRHIImplRT_UpdateBuffers(CommandList, DrawData, RenderBuffers);
		if (Sample) Sample->Copy = Mona::Review::Now() - Start;

		// Render pass
		FRHIRenderPassInfo PassInfo{};
		PassInfo.RenderTargetLayout =
			MakeImGuiRenderTargetLayout(InTargetFrameBuffer->GetFormat());
		PassInfo.ColorRenderTargets[0] = InTargetFrameBuffer;
		PassInfo.ColorClearValues[0] = ClearValue;
		const FRHIUniformBufferRange ProjectionUniform = ImGuiRHIImplRT_CreateProjectionUniform(CommandList, DrawData);

		if (Sample && Mona::Review::CapturePasses) Sample->Pass = Mona::Review::BeginPass(CommandList);
		CommandList.BeginRenderPass(PassInfo, "ImGuiRenderPass");
		ImGuiRHIImplRT_SetupRenderState(
			CommandList, DrawData, RenderBuffers, ProjectionUniform, PipelineState);

		int GlobalVertexOffset = 0;
		int GlobalIndexOffset = 0;
		FImGuiRHIDrawState DrawState;
		DrawState.OnRenderStateSetup();

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.DrawCommands");
			uint32 DrawCount = 0;
			uint32 ClippedCount = 0;
			uint32 CallbackCount = 0;
			uint32 SetupCount = 1; // Initial setup before this loop.
			uint32 ScissorCount = 0;
			uint32 TextureBindCount = 0;
			for (const ImDrawList* DrawList : DrawData->CmdLists)
			{
				for (int CmdIndex = 0; CmdIndex < DrawList->CmdBuffer.Size; CmdIndex++)
				{
					const ImDrawCmd* Cmd = &DrawList->CmdBuffer[CmdIndex];
					if (Cmd->UserCallback != nullptr)
					{
						++CallbackCount;
						DrawState.Invalidate();
						// User callback, registered via ImDrawList::AddCallback()
						// (ImDrawCallback_ResetRenderState is a special callback value used by the user to request the renderer to reset render state.)
						if (Cmd->UserCallback == ImDrawCallback_ResetRenderState)
						{
							ImGuiRHIImplRT_SetupRenderState(
								CommandList, DrawData, RenderBuffers,
								ProjectionUniform, PipelineState);
							DrawState.OnRenderStateSetup();
							++SetupCount;
						}
						else
						{
							Cmd->UserCallback(DrawList, Cmd);
						}
					}
					else
					{
						const ImVec2 ClipMin((Cmd->ClipRect.x - ClipOff.x) * ClipScale.x, (Cmd->ClipRect.y - ClipOff.y) * ClipScale.y);
						const ImVec2 ClipMax((Cmd->ClipRect.z - ClipOff.x) * ClipScale.x, (Cmd->ClipRect.w - ClipOff.y) * ClipScale.y);

						const float ScissorMinX = std::max(0.0f, ClipMin.x);
						const float ScissorMinY = std::max(0.0f, ClipMin.y);
						const float ScissorMaxX = std::min(static_cast<float>(FrameBufferWidth), ClipMax.x);
						const float ScissorMaxY = std::min(static_cast<float>(FrameBufferHeight), ClipMax.y);
						if (ScissorMaxX <= ScissorMinX || ScissorMaxY <= ScissorMinY)
						{
							++ClippedCount;
							continue;
						}
						if (DrawState.NeedsRenderStateSetup())
						{
							ImGuiRHIImplRT_SetupRenderState(CommandList, DrawData, RenderBuffers, ProjectionUniform, PipelineState);
							DrawState.OnRenderStateSetup();
							++SetupCount;
						}
						const std::array Scissor{ScissorMinX, ScissorMinY, ScissorMaxX - ScissorMinX, ScissorMaxY - ScissorMinY};
						if (DrawState.ShouldSetScissor(Scissor))
						{
							CommandList.SetScissor(Scissor[0], Scissor[1], Scissor[2], Scissor[3]);
							++ScissorCount;
						}
						auto* Texture = reinterpret_cast<FRHITexture*>(Cmd->GetTexID());
						if (DrawState.ShouldBindTexture(Texture))
						{
							FImGuiFragmentShader::FParameters ShaderParameters;
							ShaderParameters.FontTexture = Texture;
							ShaderParameters.FontSampler = GBackendState.LinearSampler;
							SetShaderParameters(CommandList, GBackendState.FragmentShader, ShaderParameters);
							++TextureBindCount;
						}

						CommandList.DrawIndexed(Cmd->ElemCount, Cmd->IdxOffset + GlobalIndexOffset, Cmd->VtxOffset + GlobalVertexOffset);
						if (Cmd->ElemCount != 0)
							if (const auto It = Observers.find(Texture); It != Observers.end())
								Consumed.Receipts.emplace_back(It->second, It->second->GetProduced());
						++DrawCount;
					}
				}
				GlobalIndexOffset += DrawList->IdxBuffer.Size;
				GlobalVertexOffset += DrawList->VtxBuffer.Size;
			}
			if (Sample)
			{
				Sample->Draws = DrawCount;
				if (Sample->Pass)
				{
					Sample->Batches = DrawCount + ClippedCount;
					Sample->Pass->Scissors = ScissorCount;
					Sample->Pass->Parameters = SetupCount + TextureBindCount;
				}
			}
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("draws={} clipped={} callbacks={} setups={} scissors={} textureBinds={} vertices={} indices={}",
				DrawCount, ClippedCount, CallbackCount, SetupCount, ScissorCount, TextureBindCount,
				DrawData->TotalVtxCount, DrawData->TotalIdxCount));
		}

		CommandList.EndRenderPass();
		if (Sample && Sample->Pass) Mona::Review::EndPass(CommandList, Sample->Pass, Consumed);
	}

	static auto ImGuiRHIImplRT_ClearViewport(
		FRHICommandListImmediate& CommandList,
		FRHITexture* InTargetFrameBuffer,
		const FClearValueBinding& ClearValue
	) -> void
	{
		FRHIRenderPassInfo PassInfo{};
		PassInfo.RenderTargetLayout =
			MakeImGuiRenderTargetLayout(InTargetFrameBuffer->GetFormat());
		PassInfo.ColorRenderTargets[0] = InTargetFrameBuffer;
		PassInfo.ColorClearValues[0] = ClearValue;
		CommandList.BeginRenderPass(PassInfo, "ImGuiRenderPass");
		CommandList.EndRenderPass();
	}

	auto ImGuiRHIImpl_RenderDrawData(const FViewportRHIRef& InViewport, ImDrawData* DrawData, FImGuiRHIImpl_WindowRenderBuffers* WindowRenderBuffers, bool bPresent) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.EnqueueViewport");
		const bool bHasDrawData = DrawData != nullptr;

		// Update textures
		if (bHasDrawData && DrawData->Textures != nullptr)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.PrepareTextures");
			for (ImTextureData* Tex : *DrawData->Textures)
			{
				if (Tex->Status != ImTextureStatus_OK)
				{
					ImGuiRHIImpl_UpdateTexture(Tex);
				}
			}
		}

		const ImVec4 WindowBgColor = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
		const FClearValueBinding ClearValue(WindowBgColor.x, WindowBgColor.y, WindowBgColor.z, 1.0f);

		// Snapshot observers on their owner thread. The render thread must never
		// read the mutable registration map or pin a display producer/World.
		FOutputObservers Observers;
		if (DrawData) for (const auto* List : DrawData->CmdLists) for (const auto& Cmd : List->CmdBuffer)
		{
			const auto It = GRegisteredTextures.find(reinterpret_cast<FRHITexture*>(Cmd.GetTexID()));
			if (It != GRegisteredTextures.end() && It->second.Receipt) Observers.emplace(It->first, It->second.Receipt);
		}
		ENQUEUE_RENDER_COMMAND(RenderWindow)([ViewportRHI = InViewport, DrawData, WindowRenderBuffers, ClearValue, bPresent,
			Observers = std::move(Observers)](FRHICommandListImmediate& CommandList) {
			DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.RenderViewport");
			check(WindowRenderBuffers != nullptr);
			auto& RenderBuffersCurrentFrame = WindowRenderBuffers->FrameRenderBuffers[GRenderFrameCounterRenderThread % FrameInFlight];
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);

			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.BeginViewport");
				CommandList.BeginDrawingViewport(ViewportRHI, nullptr);
			}

			FTextureRHIRef BackBuffer;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.GetBackBuffer");
				BackBuffer = GDynamicRHI->RHIGetViewportBackBuffer(ViewportRHI);
			}
			if (BackBuffer == nullptr)
			{
				CommandList.EndDrawingViewport(ViewportRHI, false, false);
				return;
			}

			const FGraphicsPipelineStateRHIRef PipelineState =
				ImGuiRHIImplRT_GetPipeline(BackBuffer->GetFormat());
			FConsumedViewportOutputs Consumed;
			CommandList.Transition({BackBuffer.GetReference(),
				ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			if (DrawData != nullptr
				&& DrawData->TotalVtxCount > 0
				&& DrawData->TotalIdxCount > 0
				&& PipelineState
				&& GBackendState.VertexShader
				&& GBackendState.FragmentShader)
			{
				const auto Start = Mona::Review::Now();
				Mona::Review::FSample Sample{GRenderFrameCounterRenderThread, "immediate"};
				ImGuiRHIImplRT_RenderDrawData(
					CommandList, BackBuffer, DrawData,
					RenderBuffersCurrentFrame, ClearValue, PipelineState, Observers, Consumed,
					Mona::Review::CaptureSurfaces ? &Sample : nullptr);
				if (Mona::Review::CaptureSurfaces)
				{
					Sample.Record = Mona::Review::Now() - Start;
					Sample.Surface = reinterpret_cast<uint64>(ViewportRHI.GetReference());
					Sample.Width = BackBuffer->GetSizeX();
					Sample.Height = BackBuffer->GetSizeY();
					Sample.Uploaded = DrawData->TotalVtxCount * sizeof(ImDrawVert) + DrawData->TotalIdxCount * sizeof(ImDrawIdx);
					for (const auto& Slot : WindowRenderBuffers->FrameRenderBuffers)
					{
						if (Slot.VertexBuffer) Sample.Resident += Slot.VertexBuffer->GetSize();
						if (Slot.IndexBuffer) Sample.Resident += Slot.IndexBuffer->GetSize();
					}
					Mona::Review::Append(Sample);
				}
			}
			else
			{
				ImGuiRHIImplRT_ClearViewport(CommandList, BackBuffer, ClearValue);
			}
			CommandList.Transition({BackBuffer.GetReference(),
				ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});

#if DURIN_WITH_TRACY
			if (TracyIsConnected)
			{
				uint64 RingCapacityBytes = 0;
				for (const auto& Buffers : WindowRenderBuffers->FrameRenderBuffers)
				{
					if (Buffers.VertexBuffer) RingCapacityBytes += Buffers.VertexBuffer->GetSize();
					if (Buffers.IndexBuffer) RingCapacityBytes += Buffers.IndexBuffer->GetSize();
				}
				const uint64 VertexBytes = DrawData && DrawData->TotalVtxCount > 0
					? static_cast<uint64>(DrawData->TotalVtxCount) * sizeof(ImDrawVert) : 0;
				const uint64 IndexBytes = DrawData && DrawData->TotalIdxCount > 0
					? static_cast<uint64>(DrawData->TotalIdxCount) * sizeof(ImDrawIdx) : 0;
				TracyPlot("MonaImGui.RHI.SampledViewportRingCapacityBytes", static_cast<int64>(RingCapacityBytes));
				TracyPlot("MonaImGui.RHI.SampledViewportRequestedBytes", static_cast<int64>(VertexBytes + IndexBytes));
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format(
					"viewport={} frameSlots={} logicalRingCapacityBytes={} vertexBytes={} indexBytes={}",
					static_cast<const void*>(ViewportRHI.GetReference()), FrameInFlight, RingCapacityBytes, VertexBytes, IndexBytes));
			}
#endif

			{
				DURIN_PROFILE_CPU_ZONE_NAMED("MonaImGui.RHI.EndViewport");
				if (!bPresent && Mona::Review::CapturePasses)
					WindowRenderBuffers->PendingPresentationSerial = std::move(Consumed.PresentationSerial);
				EndDrawingViewportWithReceipts(CommandList, ViewportRHI, bPresent, std::move(Consumed));
			}
		});
	}

	auto ImGuiRHIImpl_PresentViewport(const FViewportRHIRef& InViewport, FImGuiRHIImpl_WindowRenderBuffers& Buffers) -> void
	{
		ENQUEUE_RENDER_COMMAND(PresentWindow)([ViewportRHI = InViewport, &Buffers](FRHICommandListImmediate& CommandList) {
			FConsumedViewportOutputs Outputs;
			Outputs.PresentationSerial = std::move(Buffers.PendingPresentationSerial);
			EndDrawingViewportWithReceipts(CommandList, ViewportRHI, true, std::move(Outputs));
		});
	}

} // namespace Durin::MonaImGui
