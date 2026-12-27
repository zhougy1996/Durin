#include "NativeDerivedDataCacheEnvironment.h"
#include "Application/MonaApplication.h"
#include "Rendering/MonaElementBatcher.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "RHIGlobals.h"
#include "../../SceneViewWarmup.h"
#include "RenderGraphAssertionTestSupport.h"
#include "RHITransition.h"
#include "NativeRenderingEnvironment.h"
#include "Templates/GuardValue.h"
#include "Shader/GlobalShader.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "../../RDGTestParameters.h"

#include "RDG/RDG.h"
#include <gtest/gtest.h>
#include "NativeDObjectTestSupport.h"

#include "CoreGlobals.h"
#include "Console/ConsoleCommand.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#if defined(_WIN32)
#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "EditorStyle.h"
#include "Components/SceneComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Widgets/MControls.h"
#endif
#include "DynamicRHI.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/MaterialRenderProxy.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Modules/ModuleManager.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHICapabilities.h"
#include "Shader/Shader.h"
#include "Shader/ShaderMapPreparation.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Renderers/DeferredLighting.h"
#include "GBufferContract.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPassProcessor.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Resources/DeferredLightingResources.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneTestAccess.h"
#include "SceneViewProjection.h"
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	namespace
	{
		std::vector<FGPUTimingQueryRHIRef>* GPostProcessTimingQueries = nullptr;
	}

	class FEditorGridVulkanTests : public testing::Test
	{
	public:
		static auto SetUpTestSuite() -> void
		{
			// Enable presentation once, even when the window test runs last.
			FModuleManager::Get().LoadModuleChecked("Engine");
			FModuleManager::Get().LoadModuleChecked("RenderCore");
			ASSERT_TRUE(InitializeApplicationCore());
			Rendering.emplace(ERHIBackend::Vulkan, ERHIInitializationMode::Windowed);
		}

		static auto TearDownTestSuite() -> void
		{
			Rendering.reset();
			Window.reset();
			ShutdownApplicationCore();
		}

		auto TearDown() -> void override
		{
			FlushRenderingCommands();
			EXPECT_EQ(GPostProcessTimingQueries, nullptr);
			EXPECT_FALSE(IsViewRenderTelemetryObserved());
			EXPECT_EQ(GApp, PreviousApplication);
		}

	protected:
		inline static std::shared_ptr<FGenericWindow> Window;
		inline static std::optional<Testing::FScopedRenderingEnvironment> Rendering;
		const std::shared_ptr<FGenericApplication> PreviousApplication = GApp;
	};

	namespace
	{
		struct FGridScene
		{
			FScenePtr Scene;
			~FGridScene() { FSceneInterfaceTestAccess::ReleaseScene(Scene); }
		};

		FViewRenderTelemetry GLastViewTelemetry;

		struct FScopedViewTelemetry
		{
			FScopedViewTelemetry()
			{
				GLastViewTelemetry = {};
				SetViewRenderTelemetrySink([](const FViewRenderTelemetry& Value) { GLastViewTelemetry = Value; });
			}
			~FScopedViewTelemetry()
			{
				SetViewRenderTelemetrySink(nullptr);
				GLastViewTelemetry = {};
			}
		};

		auto CapturePostProcessTiming(
			const FGPUTimingQueryRHIRef& Query
		) -> void
		{
			if (GPostProcessTimingQueries != nullptr)
				GPostProcessTimingQueries->push_back(Query);
		}

		class FValidationFrame final
		{
		public:
			explicit FValidationFrame(FRHICommandListImmediate& InCommands) : Commands(InCommands)
			{
				++GRenderFrameCounterRenderThread;
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.GetExecutor().SubmitBeginFrame();
			}
			~FValidationFrame() { Commands.GetExecutor().SubmitEndFrame(); }
		private:
			FRHICommandListImmediate& Commands;
		};

		// Only the host waits between attempts. Each render command performs one pump.
		template<class FrameBody>
		auto PumpValidationFrames(FrameBody&& Body) -> bool
		{
			bool Complete = false;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				EnqueueRenderCommand("EditorGridValidationFrame", [&](FRHICommandListImmediate& Commands) {
					FValidationFrame Frame(Commands);
					Complete = Body(Commands);
				});
				FlushRenderingCommands();
				if (Complete || testing::Test::HasFatalFailure()) return Complete;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			ADD_FAILURE() << "EditorGrid resource preparation did not finish before its deadline.";
			return false;
		}

		auto PrepareValidationView(FRendererModule& Renderer, FRHICommandListImmediate& Commands,
			const FSceneViewFamily& Family, FRHITexture* Target)
			-> ERenderViewResult
		{
			Renderer.BeginFrame_RenderThread(Commands);
			TGuardValue<decltype(GPostProcessTimingQueries)> SkipWarmup(GPostProcessTimingQueries, nullptr);
			return Durin::Tests::WarmupView(Renderer, Commands, Family, Target);
		}

		auto RenderPreparedView(FRendererModule& Renderer, FSceneViewFamily Family,
			const char* Name, uint32 Width, uint32 Height, FByteBuffer& Pixels,
			uint64* RecordedDraws = nullptr, const char* ExpectedPass = nullptr) -> ERenderViewResult
		{
			auto Result = ERenderViewResult::RendererResourcesPending;
			FTextureRHIRef Target;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				if (!Target)
				{
					Target = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::SRGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
					if (!Target)
					{
						Result = ERenderViewResult::InvalidOutput;
						return true;
					}
				}
				const auto State = PrepareValidationView(Renderer, Commands, Family, Target);
				if (State == ERenderViewResult::RendererResourcesPending) return false;
				if (State != ERenderViewResult::Success)
				{
					ADD_FAILURE() << "View preparation reached terminal state " << static_cast<int>(State);
					Result = ERenderViewResult::RendererResourcesUnavailable;
					return true;
				}
				const uint64 Before = RecordedDraws ? Commands.WaitAndGetNumRecordedDrawCommands() : 0;
				Family.bCaptureGraph = ExpectedPass != nullptr;
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				Result = Outcome.Result;
				if (ExpectedPass)
				{
					EXPECT_TRUE(Outcome.GraphCapture);
					if (Outcome.GraphCapture) Tests::ExpectLivePass(*Outcome.GraphCapture, ExpectedPass);
				}
				if (RecordedDraws) *RecordedDraws = Commands.WaitAndGetNumRecordedDrawCommands() - Before;
				if (Result == ERenderViewResult::Success)
				{
					EXPECT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
				}
				return true;
			});
			return Result;
		}




		auto BuildViewMatrix(
			const FVector3& Location,
			const FVector3& Forward
		) -> FMatrix
		{
			const FVector3 Right = Math::Normalize(
				Math::Cross(FVectorConstants::Up, Forward)
			);
			const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
			FMatrix View(1.0);
			View[0][0] = Forward.x;
			View[1][0] = Forward.y;
			View[2][0] = Forward.z;
			View[3][0] = -Math::Dot(Forward, Location);
			View[0][1] = Right.x;
			View[1][1] = Right.y;
			View[2][1] = Right.z;
			View[3][1] = -Math::Dot(Right, Location);
			View[0][2] = Up.x;
			View[1][2] = Up.y;
			View[2][2] = Up.z;
			View[3][2] = -Math::Dot(Up, Location);
			return View;
		}

		auto MakeGridView(const FVector3& Forward) -> FSceneViewInitOptions
		{
			FSceneViewInitOptions View;
			View.ViewLocation = {-5.0, -5.0, 3.0};
			View.ViewMatrix = BuildViewMatrix(View.ViewLocation, Math::Normalize(Forward));
			EXPECT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
				60.0, 1.0, 0.1, 500000.0,
				View.ProjectionMatrix
			));
			View.UnconstrainedViewRect.Width = 129;
			View.UnconstrainedViewRect.Height = 129;
			View.ClearColor = {0.0f, 0.0f, 0.0f, 1.0f};
			View.Settings.Mode.RenderMode = ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode =
				EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
			View.EditorGrid.bVisible = true;
			View.EditorGrid.Height = 0.0;
			View.EditorGrid.FadeDistance = 1000.0f;
			View.EditorGrid.MinorColor = {1.0f, 1.0f, 1.0f, 1.0f};
			View.EditorGrid.MajorColor = {1.0f, 1.0f, 1.0f, 1.0f};
			View.EditorGrid.AxisXColor = {1.0f, 0.0f, 0.0f, 1.0f};
			View.EditorGrid.AxisYColor = {0.0f, 1.0f, 0.0f, 1.0f};
			return View;
		}

		auto CountVisiblePixels(const Durin::FByteBuffer& Pixels) -> size_t
		{
			size_t Result = 0;
			for (size_t Offset = 0; Offset + 3 < Pixels.size(); Offset += 4)
			{
				Result += Pixels[Offset] > std::byte{16}
								  || Pixels[Offset + 1] > std::byte{16}
								  || Pixels[Offset + 2] > std::byte{16} ?
							  1u :
							  0u;
			}
			return Result;
		}

		auto RenderOverlayCapture(
			FRendererModule& Renderer,
			FSceneInterface* Scene,
			const FVector3& Forward,
			bool bDrawGizmo = false, uint64* RecordedDraws = nullptr
		) -> Durin::FByteBuffer
		{
			FByteBuffer Pixels;
			auto View = MakeGridView(Forward);
			View.EditorGrid.bVisible = false;
			const FVector3 Center = View.ViewLocation
				+ Math::Normalize(Forward) * 5.0;
			FViewPrimitiveDrawInterface PDI(View);
			PDI.DrawPoint(Center, {1.0f, 0.0f, 0.0f, 1.0f}, 18.0f,
				ESceneDepthPriorityGroup::Foreground);
			PDI.DrawLine(Center - FVector3(0.5, 0.0, 0.0),
				Center + FVector3(0.5, 0.0, 0.0),
				{0.0f, 1.0f, 0.0f, 1.0f},
				ESceneDepthPriorityGroup::World,
				{.WidthPixels = 4.0f});
			PDI.DrawSprite(Center + FVector3(0.0, 0.0, 0.75),
				FVector2f(24.0f), FSimpleElementTexture::EditorIconAtlas(),
				{0.0f, 0.0f}, {1.0f / 3.0f, 1.0f}, FVector4f(1.0f),
				ESceneDepthPriorityGroup::Foreground);
			if (bDrawGizmo)
				View.OverlayPrimitives.push_back({EViewOverlayShape::Arrow,
					Math::TranslationMatrix(Center + FVector3(0, 0, -0.75)), FVector4f(0, 0, 1, 1)});
			FSceneViewFamily Family(Scene, View);
			EXPECT_EQ(RenderPreparedView(Renderer, Family, "EditorGridValidationColor", 129, 129, Pixels, RecordedDraws),
				ERenderViewResult::Success);
			EXPECT_FALSE(Family.GetViews().front().SimpleElements.IsSealed());
			return Pixels;
		}
	} // namespace

#if defined(_WIN32)
	TEST_F(FEditorGridVulkanTests, MonaRoundedBoxesMatchOverLoadedAndClearedTargets)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		const FVector2f Logical{64, 48};
		const FMonaRect Surface{{}, Logical};
		FMonaWindowElementList Paint;
		FMonaBrush::Rounded(0x800000ff, 10, 3, 0x8000ff00).Paint(Paint, {{4, 4}, {36, 36}}, Surface);
		FMonaBrush::Rounded(0, 4, 2, 0xffff0000).Paint(Paint, {{40, 4}, {60, 20}}, Surface);
		FMonaBrush::Rounded(0xff0000ff, 99, 99, 0xff00ff00).Paint(Paint, {{44, 24}, {48, 28}}, Surface);
		const FMonaRect Strip{{0, 40}, {64, 48}};
		FMonaBrush::Rounded(0x800000ff, 0).Paint(Paint, Strip, {{0, 40}, {31, 48}});
		FMonaBrush::Solid(0x800000ff).Paint(Paint, Strip, {{31, 40}, {64, 48}});
		FMonaBrush::Rounded(0x8000ff00, 2).Paint(Paint, {{40, 40}, {56, 48}}, Surface);
		Mona::FSurfaceBuffers Native, Overlay;
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			SCOPED_TRACE(Scale);
			const auto Size = Logical * Scale;
			auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, Logical, Size);
			auto Render = [&](Mona::FSurfaceBuffers& Buffers, bool Load) {
				FByteBuffer Bytes;
				EnqueueRenderCommand("MonaShapeReadback", [&](FRHICommandListImmediate& Cmd) {
					FValidationFrame Frame(Cmd);
					auto Target = GDynamicRHI->RHICreateTexture(Cmd,
						FRHITextureCreateDesc::Create2D("ShapeReadback", uint32(Size.x), uint32(Size.y), EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
					ASSERT_TRUE(Target);
					FConsumedViewportOutputs Outputs;
					if (Load)
					{
						Mona::FMonaSurfaceSubmission Scene{Size};
						Scene.WindowBackground = 0xff000000;
						ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Buffers, Scene, ERHIAccess::Discard, Outputs));
					}
					Packet.WindowBackground = Load ? 0xffffffff : 0xff000000;
					ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Buffers, Packet,
						Load ? ERHIAccess::ColorAttachmentReadWrite : ERHIAccess::Discard, Outputs));
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
				});
				FlushRenderingCommands();
				return Bytes;
			};
			const auto A = Render(Native, false);
			EXPECT_EQ(Native.UploadedInstances, Packet.BatchData.Instances);
			EXPECT_EQ(Render(Native, false), A);
			const auto B = Render(Overlay, true);
			ASSERT_EQ(A.size(), size_t(Size.x * Size.y) * 4);
			EXPECT_EQ(A, B);
			auto Channel = [&](int X, int Y, int C) {
				return std::to_integer<int>(A[(Y * int(Size.x) + X) * 4 + C]);
			};
			EXPECT_EQ(Channel(int(4 * Scale), int(4 * Scale), 1), 0);
			EXPECT_NEAR(Channel(int(20 * Scale), int(5 * Scale), 1), 128, 1);
			EXPECT_NEAR(Channel(int(20 * Scale), int(20 * Scale), 0), 128, 1);
			EXPECT_EQ(Channel(int(50 * Scale), int(12 * Scale), 2), 0);
			EXPECT_EQ(Channel(int(50 * Scale), int(4 * Scale), 2), 255);
			EXPECT_EQ(Channel(int(46 * Scale), int(26 * Scale), 1), 255);
			// Equal-alpha stroke and fill must neither double blend nor leave a seam.
			for (int Y = int(5 * Scale); Y < int(18 * Scale); ++Y)
				EXPECT_NEAR(Channel(int(20 * Scale), Y, 0) + Channel(int(20 * Scale), Y, 1), 128, 1);
			for (int X = int(28 * Scale); X < int(34 * Scale); ++X)
				EXPECT_NEAR(Channel(X, int(44 * Scale), 0), 128, 1);
			EXPECT_NEAR(Channel(int(48 * Scale), int(44 * Scale), 0), 64, 1);
			EXPECT_NEAR(Channel(int(48 * Scale), int(44 * Scale), 1), 128, 1);
			bool Smoothed = false;
			for (int Y = int(4 * Scale); Y < int(12 * Scale); ++Y)
				for (int X = int(4 * Scale); X < int(12 * Scale); ++X)
				{
					const int Sum = Channel(X, Y, 0) + Channel(X, Y, 1);
					Smoothed |= Sum > 1 && Sum < 126;
				}
			EXPECT_TRUE(Smoothed);
		}
	}

	TEST_F(FEditorGridVulkanTests, MonaMixedAtlasMatchesStandaloneLinearSamplingAndMissingSlotsStayTransparent)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		const FVector2f Size{64, 16};
		const FMonaRect Full{{}, Size};
		const std::array<uint8, 16> Pixels{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 255, 255, 255};
		auto A = FMonaImageData::Create(2, 2, Pixels);
		auto B = FMonaImageData::Create(1, 1, std::array<uint8, 4>{255, 0, 255, 255});
		auto Mask = std::make_shared<FMonaTextMask>();
		Mask->Width = Mask->Height = 1;
		Mask->Pixels = {128};
		auto Text = std::make_shared<FMonaTextLayout>();
		Text->Mask = Mask;
		Text->Size = Text->PixelSize = {16, 16};
		FMonaWindowElementList Paint{
			{Full, Full, 0xff000000},
			{.Bounds = {{0, 0}, {16, 16}}, .Clip = Full, .Color = 0xffffffff, .Artwork = A},
			{.Bounds = {{16, 0}, {32, 16}}, .Clip = Full, .Color = 0x80ffffff, .Text = Text},
			{.Bounds = {{32, 0}, {48, 16}}, .Clip = Full, .Color = 0xffffffff, .Artwork = B},
			{.Bounds = {{48, 0}, {64, 16}}, .Clip = Full, .Color = 0xffffffff, .UV = {{.25f, .5f}, {1, 1}}, .Artwork = A}
		};
		Mona::FArtworkAtlas Atlas;
		auto Shared = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
		auto Separate = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size);
		ASSERT_EQ(Shared.BatchData.Batches.size(), 1u);
		ASSERT_EQ(Shared.BatchData.Batches.front().Count, 5u);
		ASSERT_EQ(Separate.BatchData.Batches.size(), 3u);
		auto NoImage = Shared, NoMask = Shared;
		NoImage.Resources.at(Shared.BatchData.Batches.front().Image) = {};
		NoMask.Resources.at(Shared.BatchData.Batches.front().Mask) = {};
		Paint[2].Color = 0xff00ff00;
		auto Changed = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
		FByteBuffer Actual, Expected, OnlyMask, OnlyImage, Partial, Reference, Restored;
		EnqueueRenderCommand("MixedSurfaceReadback", [&](FRHICommandListImmediate& Cmd) {
			FValidationFrame Frame(Cmd);
			Mona::FSurfaceBuffers Buffers;
			auto Render = [&](Mona::FMonaSurfaceSubmission& Packet, FByteBuffer& Bytes, Mona::FSurfaceBuffers& Storage) {
				auto Target = GDynamicRHI->RHICreateTexture(Cmd,
					FRHITextureCreateDesc::Create2D("MixedSurface", 64, 16, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				FConsumedViewportOutputs Outputs;
				ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Storage, Packet, ERHIAccess::Discard, Outputs));
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
			};
			Render(Separate, Expected, Buffers);
			Render(Shared, Actual, Buffers);
			Render(NoImage, OnlyMask, Buffers);
			Render(NoMask, OnlyImage, Buffers);
			Render(Changed, Partial, Buffers);
			Render(Shared, Restored, Buffers);
			Mona::FSurfaceBuffers Fresh;
			Render(Changed, Reference, Fresh);
		});
		FlushRenderingCommands();
		ASSERT_EQ(Actual.size(), 64u * 16 * 4);
		EXPECT_NE(Actual, Partial);
		EXPECT_EQ(Reference, Partial);
		EXPECT_EQ(Actual, Restored);
		ASSERT_EQ(Expected.size(), Actual.size());
		ASSERT_EQ(OnlyMask.size(), Actual.size());
		ASSERT_EQ(OnlyImage.size(), Actual.size());
		for (size_t I = 0; I < Actual.size(); ++I)
			ASSERT_NEAR(std::to_integer<int>(Actual[I]), std::to_integer<int>(Expected[I]), 1) << I;
		EXPECT_EQ(Actual[0], std::byte{255});
		EXPECT_NEAR(std::to_integer<int>(Actual[16 * 4]), 64, 1);
		EXPECT_EQ(OnlyMask[0], std::byte{0});
		EXPECT_EQ(OnlyMask[16 * 4], Actual[16 * 4]);
		EXPECT_EQ(OnlyImage[0], Actual[0]);
		EXPECT_EQ(OnlyImage[16 * 4], std::byte{0});
	}

	TEST_F(FEditorGridVulkanTests, MonaSkippedProducersPreserveDrawOrderBindingsAndOverlay)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		const FVector2f Size{32, 16};
		const FMonaRect Full{{}, Size}, Left{{}, {16, 16}};
		const std::array<uint8, 4> Green{0, 255, 0, 255};
		auto Image = FMonaImageData::Create(1, 1, Green);
		const std::array<uint8, 4> White{255, 255, 255, 255};
		FMonaDrawElement Red{.Bounds = Full, .Clip = Left, .Color = 0x800000ff, .Artwork = FMonaImageData::Create(1, 1, White)};
		FMonaDrawElement Tint{.Bounds = Full, .Clip = Left, .Color = 0x80ffffff, .Artwork = Image};
		auto Skipped = Red;
		Skipped.Clip = Full;
		auto Packet = Mona::FMonaElementBatcher::AddElements({Red, Tint, Skipped, Tint, Skipped, Red}, Size, Size);
		ASSERT_EQ(Packet.BatchData.Batches.size(), 6u);
		auto First = std::make_shared<FViewportOutputReceipt>();
		auto Failed = std::make_shared<FViewportOutputReceipt>();
		auto Pending = std::make_shared<FViewportOutputReceipt>();
		auto Last = std::make_shared<FViewportOutputReceipt>();
		First->RecordProduced(7);
		Failed->RecordProduced(8, true);
		Last->RecordProduced(9);
		Packet.Receipts = {First, Failed, Last, Pending};
		Packet.BatchData.Batches[1].ReceiptIndex = 0;
		Packet.BatchData.Batches[2].ReceiptIndex = 1;
		Packet.BatchData.Batches[3].ReceiptIndex = 2;
		Packet.BatchData.Batches[4].ReceiptIndex = 3;
		FByteBuffer Bytes;
		EnqueueRenderCommand("MonaOrderedOverlay", [&](FRHICommandListImmediate& Cmd) {
			FValidationFrame Frame(Cmd);
			auto Target = GDynamicRHI->RHICreateTexture(Cmd,
				FRHITextureCreateDesc::Create2D("OrderedOverlay", 32, 16, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Target);
			Mona::FSurfaceBuffers Native, Overlay;
			FConsumedViewportOutputs Outputs;
			Mona::FMonaSurfaceSubmission Scene{Size};
			Scene.WindowBackground = 0xffff0000;
			ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Native, Scene, ERHIAccess::Discard, Outputs));
			const auto Before = Cmd.TryGetNumRecordedDrawCommands();
			ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Overlay, Packet, ERHIAccess::ColorAttachmentReadWrite, Outputs));
			ASSERT_TRUE(Before);
			EXPECT_EQ(Cmd.TryGetNumRecordedDrawCommands(), *Before + 4);
			ASSERT_EQ(Outputs.Receipts.size(), 2u);
			EXPECT_EQ(Outputs.Receipts[0], std::make_pair(First, uint64{7}));
			EXPECT_EQ(Outputs.Receipts[1], std::make_pair(Last, uint64{9}));
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
		});
		FlushRenderingCommands();
		ASSERT_EQ(Bytes.size(), 32u * 16 * 4);
		// Red, green, green, red over blue. The right side must retain the loaded scene.
		EXPECT_NEAR(std::to_integer<int>(Bytes[0]), 144, 2);
		EXPECT_NEAR(std::to_integer<int>(Bytes[1]), 96, 2);
		EXPECT_NEAR(std::to_integer<int>(Bytes[2]), 16, 2);
		EXPECT_EQ(std::to_integer<int>(Bytes[24 * 4 + 2]), 255);
	}

	static auto ReadMonaSurface(FRHICommandListImmediate& Cmd, Mona::FSurfaceResources& Resources,
		Mona::FMonaSurfaceSubmission& Packet, FByteBuffer& Bytes) -> void
	{
		Mona::FSurfaceBuffers Buffers;
		auto Target = GDynamicRHI->RHICreateTexture(Cmd,
			FRHITextureCreateDesc::Create2D("MonaReadback", uint32(Packet.Pixels.x), uint32(Packet.Pixels.y), EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
		ASSERT_TRUE(Target);
		FConsumedViewportOutputs Outputs;
		ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, Resources, Buffers, Packet, ERHIAccess::Discard, Outputs));
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
	}

	TEST_F(FEditorGridVulkanTests, MonaMiddleDetailsExpansionMatchesFullLayoutBatchesAndPixels)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		FEditorStyle Publisher;
		ASSERT_TRUE(Publisher.Publish({}));
		Mona::FMonaApplication::Create();
		struct FShutdown
		{
			~FShutdown() { Mona::FMonaApplication::Shutdown(); }
		} Shutdown;
		for (const float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			SCOPED_TRACE(Scale);
			TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
			auto View = CreateDetailView({.Project = [](const IDetailLayoutBuilder& Layout) {
				std::vector<PropertyEditor::FRetainedDetailRow> Rows;
				for (const auto& Name : {"First", "Middle", "Last"})
				{
					FDetailWidgetRow Content;
					Content.WholeRowContent([Name](const FDetailWidgetContext&) {
						auto Box = std::make_shared<MBox>(FVector2f{100, 32}, 0x807733aa);
						Box->SetName(Name);
						return FDetailWidgetContent{Box};
					});
					Rows.emplace_back(PropertyEditor::FRetainedCustomRow{Layout.GetObject(),
						{{Name, Name, std::string_view(Name) == "Middle"}}, std::move(Content)});
				}
				return Rows;
			}});
			View->SetObject(Component.Get());
			FMonaWidgetRoot Root;
			const FVector2f Logical{400, 480};
			const auto Pixels = Logical * Scale;
			Root.SetStyleSource(Publisher.GetSource());
			Root.SetSurface(Logical, Scale);
			ASSERT_TRUE(Root.SetContent(View->AsWidget()));
			View->Tick();
			Mona::FMonaElementBatcher Batcher;
			auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0, 1.0), Logical, Pixels, &Root); };
			auto FindRow = [&](FName Name) -> std::shared_ptr<MWidget> {
				for (int Y = 0; Y < int(Pixels.y); Y += 4)
					if (auto Hit = Root.Pick({80, float(Y)}); Hit && Hit->GetName() == Name) return Hit;
				return {};
			};
			Submit();
			auto Last = FindRow("Last");
			ASSERT_TRUE(Last);
			const auto Before = Last->GetArrangedGeometry().Bounds;
			ASSERT_FALSE(FindRow("Middle"));
			int Groups = 0;
			for (int I = 0; I < 16 && Groups < 2; ++I)
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
				if (auto Focus = Root.GetFocus(); Focus && Focus->GetName() == FName("DetailsGroup")) ++Groups;
			}
			ASSERT_EQ(Groups, 2);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
			auto Expanded = Submit();
			auto Middle = std::dynamic_pointer_cast<MBox>(FindRow("Middle"));
			ASSERT_TRUE(Middle);
			const auto Moved = Last->GetArrangedGeometry().Bounds;
			EXPECT_GT(Moved.Min.y, Before.Min.y);
			const auto Center = (Moved.Min + Moved.Max) * (Scale * 0.5f);
			EXPECT_EQ(Root.Pick(Center), Last);

			auto Compare = [&](Mona::FMonaSurfaceSubmission& Actual) {
				const auto Bounds = Middle->GetArrangedGeometry().Bounds;
				Root.RequestFullRebuild();
				auto Full = Mona::FMonaElementBatcher::AddElements(*Root.Update(0, 1.0), Logical, Pixels);
				EXPECT_EQ(Middle->GetArrangedGeometry().Bounds, Bounds);
				EXPECT_EQ(Last->GetArrangedGeometry().Bounds, Moved);
				EXPECT_EQ(Root.Pick(Center), Last);
				EXPECT_EQ(FindRow("Middle"), Middle);
				ASSERT_EQ(Actual.BatchData.Batches.size(), Full.BatchData.Batches.size());
				for (size_t I = 0; I < Actual.BatchData.Batches.size(); ++I)
				{
					const auto& A = Actual.BatchData.Batches[I];
					const auto& B = Full.BatchData.Batches[I];
					EXPECT_EQ(A.First, B.First);
					EXPECT_EQ(A.Count, B.Count);
					EXPECT_EQ(A.Scissor, B.Scissor);
					EXPECT_EQ(A.Image, B.Image);
					EXPECT_EQ(A.Mask, B.Mask);
				}
				FByteBuffer PixelsA, PixelsB;
				EnqueueRenderCommand("MonaDetailsReadback", [&](FRHICommandListImmediate& Cmd) {
					FValidationFrame Frame(Cmd);
					ReadMonaSurface(Cmd, *Resources, Actual, PixelsA);
					ReadMonaSurface(Cmd, *Resources, Full, PixelsB);
				});
				FlushRenderingCommands();
				ASSERT_EQ(PixelsA.size(), size_t(Pixels.x * Pixels.y) * 4);
				EXPECT_EQ(PixelsA, PixelsB);
			};
			Compare(Expanded);
			Submit();
			auto Warm = Submit();
			EXPECT_EQ(Warm.CompiledInstances, 0u);
			EXPECT_EQ(Root.GetLastPaintStats().Painted, 0u);
			Compare(Warm);
			Submit();
			Middle->SetColor(0x80aa3377);
			auto Changed = Submit();
			EXPECT_EQ(Root.GetLastPaintStats().Painted, 1u);
			EXPECT_EQ(Changed.CompiledInstances, 1u);
			EXPECT_GT(Changed.ReusedRanges, 0u);
			Compare(Changed);
			View->Close();
		}
	}

	TEST_F(FEditorGridVulkanTests, MonaInheritedClipMatchesBoundedSiblings)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		FEditorStyle Publisher;
		ASSERT_TRUE(Publisher.Publish(FEditorTheme{}));
		Mona::FMonaApplication::Create();
		struct FShutdown
		{
			~FShutdown() { Mona::FMonaApplication::Shutdown(); }
		} Shutdown;
		const FVector2f Logical{192, 160};
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Publisher.GetSource());
		auto Stack = std::make_shared<MVerticalBox>();
		std::vector<std::shared_ptr<MWidget>> Rows{
			std::make_shared<MBox>(FVector2f{192, 40}, 0xff3377cc),
			std::make_shared<MBox>(FVector2f{192, 40}, 0xffaa5522),
			MButton::Create("Apply", [] {}),
			MCheckBox::Create("Enabled", true, [](bool) {})
		};
		for (const auto& Row : Rows) ASSERT_TRUE(Stack->AddChild(Row, FMonaBoxSize::Fill()));
		ASSERT_TRUE(Root.SetContent(Stack));
		Mona::FMonaElementBatcher Batcher;
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			Root.SetSurface(Logical, Scale);
			const auto Size = Logical * Scale;
			auto Paint = *Root.Update();
			ASSERT_TRUE(std::ranges::any_of(Paint, [](const FMonaDrawElement& Box) { return Box.Text != nullptr; }));
			auto Full = Mona::FMonaElementBatcher::AddElements(Paint, Logical, Size);
			const auto Cold = Batcher.AddCachedElements(Root.Update(), Logical, Size);
			auto Shared = Batcher.AddCachedElements(Root.Update(), Logical, Size);
			EXPECT_GT(Cold.CompiledInstances, 0u);
			EXPECT_EQ(Shared.CompiledInstances, 0u);
			EXPECT_EQ(Shared.BatchData.Instances, Cold.BatchData.Instances);
			// Compare against explicit row masks without changing geometry or material order.
			for (auto& Box : Paint)
			{
				const auto Center = (Box.Bounds.Min + Box.Bounds.Max) * 0.5f;
				const auto Row = std::ranges::find_if(Rows, [&](const auto& Widget) {
					return Widget->GetArrangedGeometry().Bounds.Contains(Center);
				});
				ASSERT_NE(Row, Rows.end());
				const auto Clip = (*Row)->GetArrangedGeometry().Clip;
				Box.Clip.Min.y = std::max(Box.Clip.Min.y, Clip.Min.y);
				Box.Clip.Max.y = std::min(Box.Clip.Max.y, Clip.Max.y);
			}
			auto Local = Mona::FMonaElementBatcher::AddElements(Paint, Logical, Size);
			ASSERT_LT(Shared.BatchData.Batches.size(), Local.BatchData.Batches.size());
			FByteBuffer Actual, Reference, Rebuilt;
			EnqueueRenderCommand("MonaClipReadback", [&](FRHICommandListImmediate& Cmd) {
				FValidationFrame Frame(Cmd);
				ReadMonaSurface(Cmd, *Resources, Shared, Actual);
				ReadMonaSurface(Cmd, *Resources, Full, Rebuilt);
				ReadMonaSurface(Cmd, *Resources, Local, Reference);
			});
			FlushRenderingCommands();
			ASSERT_EQ(Actual.size(), size_t(Size.x * Size.y) * 4);
			EXPECT_EQ(Actual, Rebuilt) << Scale;
			EXPECT_EQ(Actual, Reference) << Scale;
		}
	}

	TEST_F(FEditorGridVulkanTests, MonaEditorControlStatesAtFixedDensity)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		FEditorStyle Publisher;
		FEditorTheme Theme;
		ASSERT_TRUE(Publisher.Publish(Theme));
		Mona::FMonaApplication::Create();
		const FVector2f Stride{160, 34};
		const FVector2f Inset{8, 7};
		const FVector2f Logical = Stride * 4.f + FVector2f{8, 8};
		const FVector2f Cell{152, Theme.ControlHeight};
		FMonaWindowElementList Matrix;
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Publisher.GetSource());
		Root.SetSurface(Cell, 2);
		// Record real snapshots. Each row uses the same hit rectangle in every column.
		int Index = 0;
		auto Capture = [&](uint32 Expected) {
			const auto Paint = Root.Update();
			EXPECT_TRUE(std::ranges::any_of(*Paint, [&](const FMonaDrawElement& Box) {
				return Box.Color == Expected || Box.Shape.OutlineColor == Expected;
			})) << Index;
			const auto Offset = Inset + FVector2f{Index % 4, Index / 4} * Stride;
			for (auto Box : *Paint)
			{
				Box.Bounds.Min += Offset;
				Box.Bounds.Max += Offset;
				Box.Clip.Min += Offset;
				Box.Clip.Max += Offset;
				Matrix.push_back(std::move(Box));
			}
			++Index;
		};
		auto Button = MButton::Create("Apply", [] { ADD_FAILURE(); });
		Root.SetContent(Button);
		Capture(Theme.Raised);
		Root.Dispatch({EMonaInput::Move, {24, 24}});
		Capture(Theme.Hover);
		Root.Dispatch({EMonaInput::Down, {24, 24}});
		Capture(Theme.Pressed);
		Button->SetEnabled(false);
		Capture(Theme.Disabled);
		Root.Dispatch({EMonaInput::Up, {24, 24}});
		Root.Dispatch({EMonaInput::Move, {400, 24}});

		auto Check = MCheckBox::Create("Enabled", false, [](bool) { ADD_FAILURE(); });
		Root.SetContent(Check);
		Capture(Theme.Muted);
		const auto Desired = Check->GetCachedDesiredSize();
		Check->SetChecked(true);
		Capture(Theme.Focus);
		Check->SetChecked({});
		Capture(Theme.Foreground);
		EXPECT_EQ(Desired, Check->GetCachedDesiredSize());
		Root.SetFocus(Check);
		Capture(Theme.Focus);

		auto Edit = std::make_shared<MEditableText>("Sample", [](const std::string&, EMonaTextCommit) { return false; });
		Root.SetContent(Edit);
		Capture(Theme.Input);
		Edit->SetReadOnly(true);
		Capture(Theme.Muted);
		Edit->SetReadOnly(false);
		Root.SetFocus(Edit);
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control});
		Capture(Theme.Selection);
		Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'});
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		EXPECT_TRUE(Edit->HasValidationError());
		Capture(Theme.Warning);
		Theme.Foreground = 0xffccddee;
		EXPECT_TRUE(Publisher.Publish(Theme));
		Root.Update();
		EXPECT_EQ(Edit->GetDraft(), "x");
		EXPECT_TRUE(Edit->HasValidationError());

		struct FDropRow final : MTableRow
		{
			auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
			{
				return std::make_shared<FMonaDragDropOperation>();
			}
			auto OnCanAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone Zone, FMonaListItemId) const
				-> std::optional<EMonaItemDropZone> override { return Zone; }
		};
		const FMonaListItemId Items[] = {{1}};
		auto List = std::make_shared<MListView>(Cell.y, FMonaListItemsSource::Create(Items),
			[](FMonaListItemId, std::shared_ptr<MWidget>) {
				auto Row = std::make_shared<FDropRow>();
				Row->SetContent(std::make_shared<MLabel>("Camera"));
				return Row;
			});
		Root.SetContent(List);
		List->SetSelectionMode(EMonaSelectionMode::Single);
		List->SetSelection({1});
		Capture(Theme.InactiveSelection);
		Root.SetFocus(List);
		Capture(Theme.Selection);
		const auto Row = std::static_pointer_cast<FDropRow>(List->GetVisibleRow(0));
		ASSERT_TRUE(Row);
		Root.Dispatch({EMonaInput::Down, {12, 12}});
		Root.Dispatch({EMonaInput::Move, {60, 48}});
		EXPECT_EQ(Row->GetItemDropZone(), EMonaItemDropZone::BelowItem);
		Capture(Theme.Focus);
		Root.Dispatch({EMonaInput::Move, {60, 26}});
		EXPECT_EQ(Row->GetItemDropZone(), EMonaItemDropZone::OntoItem);
		Capture(Theme.Focus);
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
		Mona::FMonaApplication::Shutdown();

		const auto Size = Logical * 2.f;
		auto Packet = Mona::FMonaElementBatcher::AddElements(Matrix, Logical, Size);
		Packet.WindowBackground = Theme.Panel;
		Mona::FSurfaceBuffers Buffers;
		FByteBuffer Bytes;
		EnqueueRenderCommand("MonaControlsReadback", [&](FRHICommandListImmediate& Cmd) {
			FValidationFrame Frame(Cmd);
			auto Target = GDynamicRHI->RHICreateTexture(Cmd,
				FRHITextureCreateDesc::Create2D("Controls", uint32(Size.x), uint32(Size.y), EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Target);
			FConsumedViewportOutputs Outputs;
			ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Buffers, Packet, ERHIAccess::Discard, Outputs));
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
		});
		FlushRenderingCommands();
		ASSERT_EQ(Bytes.size(), size_t(Size.x * Size.y) * 4);
		if (const auto* Path = std::getenv("DURIN_MONA_CONTROL_RGBA"))
			std::ofstream(Path, std::ios::binary).write(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
		// No two states in a row may collapse to the same rendered result.
		auto Scanline = [&](int X, int Y, int Line) {
			const auto Origin = (Inset + FVector2f{X, Y} * Stride) * 2.f;
			return Bytes.data() + (size_t(Origin.y + Line) * size_t(Size.x) + size_t(Origin.x)) * 4;
		};
		for (int Y = 0; Y < 4; ++Y)
			for (int A = 0; A < 4; ++A)
				for (int B = A + 1; B < 4; ++B)
				{
					bool Different = false;
					for (int Line = 0; Line < Cell.y * 2 && !Different; ++Line)
					{
						const auto Start = Scanline(A, Y, Line);
						Different = !std::equal(Start, Start + size_t(Cell.x * 2) * 4, Scanline(B, Y, Line));
					}
					EXPECT_TRUE(Different) << Y << " " << A << " " << B;
				}
	}

	TEST_F(FEditorGridVulkanTests, MonaGlyphAtlasMatchesWholeLineAtDisplayScales)
	{
		auto Resources = Mona::CreateSurfaceResources([](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
			return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
		});
		ASSERT_TRUE(Resources);
		Mona::FMonaApplication::Create();
		FVector2f Logical{256, 48};
		FMonaWidgetRoot Root, Reference;
		FMonaLabelStyle Style{.Padding = 5};
		// Exercise one continuous glyph run independently of numeric slot geometry.
		auto Run = std::make_shared<MLabel>("", Style);
		auto Background = std::make_shared<MBorder>();
		Background->SetContent(Run);
		Style.Text.bUseGlyphAtlas = false;
		auto Label = std::make_shared<MLabel>("", Style);
		Root.SetContent(Background);
		Reference.SetContent(Label);
		Mona::FSurfaceBuffers AtlasBuffers, PlainBuffers, DelayedBuffers, RGBABuffers;
		auto Render = [&](Mona::FSurfaceBuffers& Buffers, const FMonaWindowElementList& Paint, FVector2f Pixels,
			bool RGBAReference = false, const Mona::FMonaSurfaceSubmission* Cached = nullptr) {
			FByteBuffer Bytes;
			auto Packet = Cached ? *Cached : Mona::FMonaElementBatcher::AddElements(Paint, Logical, Pixels);
			EnqueueRenderCommand("MonaTextReadback", [&](FRHICommandListImmediate& Cmd) {
				FValidationFrame Frame(Cmd);
				auto Target = GDynamicRHI->RHICreateTexture(Cmd,
					FRHITextureCreateDesc::Create2D("MonaReadback", uint32(Pixels.x), uint32(Pixels.y), EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				if (RGBAReference)
				{
					// Reconstruct the previous white RGBA mask and sample it as a normal image.
					for (auto& Resource : Packet.Resources)
					{
						if (!Resource.Text) continue;
						const auto Mask = std::move(Resource.Text);
						std::vector<uint32> RGBA;
						RGBA.reserve(Mask->Pixels.size());
						for (uint8 Alpha : Mask->Pixels) RGBA.push_back(0x00ffffffu | (uint32(Alpha) << 24));
						Resource.Texture = GDynamicRHI->RHICreateTexture(Cmd,
							FRHITextureCreateDesc::Create2D("MonaRGBAReference", Mask->Width, Mask->Height, EPixelFormat::RGBA8_UNORM)
								.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy));
						Cmd.UpdateTexture2D(Resource.Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Mask->Width, Mask->Height),
							Mask->Width * 4, std::as_bytes(std::span(RGBA)));
						Cmd.Transition({Resource.Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
					}
					auto Quads = std::make_shared<std::vector<Mona::FMonaQuadInstance>>(Packet.BatchData.GetQuads());
					for (auto& Quad : *Quads)
						if (Quad.Source == Mona::FMonaQuadInstance::Mask) Quad.Source = Mona::FMonaQuadInstance::Image;
					Packet.BatchData.Instances = std::move(Quads);
					for (auto& Batch : Packet.BatchData.Batches) Batch.Image = std::exchange(Batch.Mask, Mona::FMonaRenderBatch::Unbound);
				}
				FConsumedViewportOutputs Outputs;
				ASSERT_TRUE(Mona::FMonaRHIRenderingPolicy::DrawElements(Cmd, Target, *Resources, Buffers, Packet, ERHIAccess::Discard, Outputs));
				ASSERT_EQ(Buffers.Textures.size(), Paint.empty() || RGBAReference ? 0u : 1u);
				if (!Buffers.Textures.empty())
				{
					EXPECT_TRUE(Buffers.Textures.contains(Packet.ResourceFor(Packet.BatchData.Batches.back().Mask).Text));
					EXPECT_EQ(Buffers.Textures.at(Packet.ResourceFor(Packet.BatchData.Batches.back().Mask).Text).Texture->GetFormat(), EPixelFormat::R8_UNORM);
				}
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Target, 0, 0, Bytes));
			});
			FlushRenderingCommands();
			return Bytes;
		};
		// Reuse the same surfaces across monitor changes, including transitions back to 100%.
		FByteBuffer Initial;
		std::shared_ptr<const FMonaWindowElementList> Original;
		Mona::FMonaElementBatcher DelayedBatcher;
		FTextureRHIRef DelayedTexture;
		std::weak_ptr<const FMonaTextMask> PreviousCoverage;
		for (float Scale : {1.f, 1.25f, 1.5f, 1.75f, 2.f, 2.25f, 2.f, 1.5f, 2.f, 1.f})
		{
			Root.SetSurface(Logical, Scale);
			// Independent 1:1 DirectWrite reference at the physical em size.
			Reference.SetSurface(Logical * Scale, 1);
			Style.Text.FontSize = 16 * Scale;
			Label->SetStyle(Style);
			for (double Value : {0., -12.375, 123.456, 9.875, 0.})
			{
				SCOPED_TRACE(std::format("DPI={} value={}", Scale, Value));
				Run->SetText(std::format("位置 X2={:.3f} m", Value));
				Label->SetText(std::format("位置 X2={:.3f} m", Value));
				auto Atlas = *Root.Update();
				EXPECT_FALSE(Atlas.back().Text->Glyphs.empty());
				auto Plain = *Reference.Update();
				Plain.insert(Plain.begin(), Atlas.front());
				for (auto* Box : {&Atlas.back(), &Plain.back()})
				{
					if (Value < 0)
					{
						Box->Bounds.Min += FVector2f{0.5f, 0.25f};
						Box->Bounds.Max += FVector2f{0.5f, 0.25f};
					}
					if (Value == 123.456) Box->Clip.Max.x = 97.5f;
					if (Value == 9.875) Box->Color = 0xccf6f3ed;
				}
				if (Scale > 1)
				{
					auto& Box = Plain.back();
					const auto P = Box.Bounds.Min * Scale;
					Box.Bounds.Min = FVector2f(std::round(P.x), std::round(P.y)) / Scale;
					Box.Bounds.Max = Box.Bounds.Min + Box.Text->Size / Scale;
					Box.Clip = Atlas.back().Clip;
				}
				const auto A = Render(AtlasBuffers, Atlas, Logical * Scale);
				EXPECT_EQ(A, Render(RGBABuffers, Atlas, Logical * Scale, true));
				EXPECT_TRUE(PreviousCoverage.expired());
				const bool Direct = Value != 9.875 && (Scale > 1 || Value >= 0);
				EXPECT_EQ(AtlasBuffers.Textures.contains(Atlas.back().Text->Mask), Direct);
				if (!Direct && !AtlasBuffers.Textures.empty())
					PreviousCoverage = AtlasBuffers.Textures.begin()->first;
				if (Scale == 1.f && Value == 0.)
				{
					if (Initial.empty())
					{
						Initial = A;
						Original = std::make_shared<const FMonaWindowElementList>(Atlas);
						const auto Cold = DelayedBatcher.AddCachedElements(Original, Logical, Logical);
						EXPECT_EQ(Render(DelayedBuffers, Atlas, Logical, false, &Cold), A);
						ASSERT_TRUE(DelayedBuffers.Textures.contains(Atlas.back().Text->Mask));
						DelayedTexture = DelayedBuffers.Textures.begin()->second.Texture;
					}
					else EXPECT_EQ(A, Initial);
				}
				// The second surface skips all intermediate updates, including DPI changes.
				if (Scale == 1 && Value == 123.456)
				{
					const auto Warm = DelayedBatcher.AddCachedElements(Original, Logical, Logical);
					EXPECT_EQ(Warm.CompiledInstances, 0u);
					EXPECT_EQ(Render(DelayedBuffers, *Original, Logical, false, &Warm), Initial);
					const auto& Page = Original->back().Text->Mask;
					ASSERT_TRUE(DelayedBuffers.Textures.contains(Page));
					EXPECT_EQ(DelayedBuffers.Textures.at(Page).Revision, Page->Revision);
					EXPECT_EQ(DelayedBuffers.Textures.at(Page).Texture, DelayedTexture);
					EXPECT_EQ(Render(DelayedBuffers, Atlas, Logical), A);
				}
				const auto B = Render(PlainBuffers, Plain, Logical * Scale);
				EXPECT_EQ(A.size(), size_t(Logical.x * Logical.y * Scale * Scale * 4));
				EXPECT_EQ(A.size(), B.size());
				int MaxDelta = 0, Changed = 0, Ink = 0;
				for (size_t I = 0; I < std::min(A.size(), B.size()); ++I)
				{
					const auto Delta = std::abs(int(A[I]) - int(B[I]));
					MaxDelta = std::max(MaxDelta, Delta);
					Changed += Delta > 1;
					Ink += I % 4 == 0 && int(B[I]) > 160;
				}
				EXPECT_GT(Ink, 50);
				EXPECT_LE(MaxDelta, 1) << " changed=" << Changed;
			}
		}
		// The same mixed line fits at 150% and uses whole-line outlines at 200%.
		Logical = {600, 144};
		Style.Text.FontSize = 64;
		Label->SetStyle(Style);
		Label->SetText("位置 WÁgj");
		Style.Text.bUseGlyphAtlas = true;
		Root.SetContent(std::make_shared<MLabel>("位置 WÁgj", Style));
		for (float Scale : {1.25f, 1.5f, 2.f, 1.5f})
		{
			SCOPED_TRACE(Scale);
			Root.SetSurface(Logical, Scale);
			Reference.SetSurface(Logical, Scale);
			auto Paint = Root.Update();
			EXPECT_EQ(Paint->back().Text->Glyphs.empty(), Scale == 2.f);
			const auto A = Render(AtlasBuffers, *Paint, Logical * Scale);
			const auto B = Render(PlainBuffers, *Reference.Update(), Logical * Scale);
			EXPECT_EQ(A, B);
		}
		// The last draw used the reference surface. Retire both caches without a
		// subsequent textured draw that would replace a stale shader binding.
		ASSERT_EQ(PlainBuffers.Textures.size(), 1u);
		auto LastTexture = PlainBuffers.Textures.begin()->second.Texture;
		ASSERT_EQ(AtlasBuffers.Textures.size(), 1u);
		auto LastAtlas = AtlasBuffers.Textures.begin()->second.Texture;
		Render(DelayedBuffers, {}, Logical);
		Render(AtlasBuffers, {}, Logical);
		Render(PlainBuffers, {}, Logical);
		EnqueueRenderCommand("MonaTextRetirement", [&](FRHICommandListImmediate& Cmd) {
			Cmd.BlockUntilGPUIdle();
			EXPECT_EQ(LastTexture->GetRefCount(), 1u);
			EXPECT_EQ(LastAtlas->GetRefCount(), 1u);
			EXPECT_EQ(DelayedTexture->GetRefCount(), 1u);
		});
		FlushRenderingCommands();
		Mona::FMonaApplication::Shutdown();
	}
#endif

    TEST_F(FEditorGridVulkanTests, ImGuiAutomaticBindingsPreserveClippingAndColor)
    {
        FShaderCompileOptions Options(VulkanShaderTarget);
        Options.EntryPoints = {"VertexMain", "FragmentMain"};
        Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
        auto VertexType = MakeShaderType<FShader>("ImGuiDrawVertex", "/Engine/ImGui", EShaderFrequency::Vertex, "VertexMain");
        auto FragmentType = MakeShaderType<FShader>("ImGuiDrawFragment", "/Engine/ImGui", EShaderFrequency::Fragment, "FragmentMain");
        const std::array<const FShaderType*, 2> Types{&VertexType, &FragmentType};
        FShaderMapBase Map;
        const auto Prepared = InitializeShaderMapFromTypesSync(Map, Types, Options);
        ASSERT_TRUE(Prepared) << Prepared.Error;
        EnqueueRenderCommand("ImGuiAllocationReadback", [&](FRHICommandListImmediate& Commands) {
            FValidationFrame Frame(Commands);
            const FShaderRHIRef Vertex(Map.GetShader(Types[0])->GetOrCreateRHIShader());
            const FShaderRHIRef Fragment(Map.GetShader(Types[1])->GetOrCreateRHIShader());
            ASSERT_TRUE(Vertex); ASSERT_TRUE(Fragment);
				struct FImGuiVertex
				{
					float Position[2];
					float UV[2];
					float Color[4];
				};
				// Top-half UI rectangle: asymmetric coverage exposes clip-space Y inversion.
				const FImGuiVertex Vertices[6] = {
					{{0, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}}};
				auto VertexDesc = FRHIBufferCreateDesc::Create(
					"Authored ImGui vertices", sizeof(Vertices), sizeof(FImGuiVertex),
					EBufferUsageFlags::VertexBuffer);
				VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
				auto VertexResult = GDynamicRHI->RHICreateBuffer(
					Commands, VertexDesc);
				ASSERT_TRUE(VertexResult);
				auto VertexBuffer = std::move(VertexResult);
				FVertexDeclarationElementList Elements{};
				Elements[0] = {0, 0, EVertexElementType::Float2, 0,
					sizeof(FImGuiVertex)};
				Elements[1] = {0, 8, EVertexElementType::Float2, 1,
					sizeof(FImGuiVertex)};
				Elements[2] = {0, 16, EVertexElementType::Float4, 2,
					sizeof(FImGuiVertex)};
				auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
				ASSERT_TRUE(Declaration);
				const std::array<uint8_t, 4> FontPixel{128, 64, 255, 255};
				auto FontDesc = FRHITextureCreateDesc::Create2D(
					"Authored ImGui font", 1, 1, EPixelFormat::RGBA8_UNORM);
				FontDesc.SetFlags(ETextureCreateFlags::ShaderResource);
				auto FontResult = GDynamicRHI->RHICreateTexture(Commands, FontDesc);
				ASSERT_TRUE(FontResult);
				auto Font = std::move(FontResult);
				Commands.UpdateTexture2D(Font.GetReference(),
					0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4,
					std::as_bytes(std::span(FontPixel)));
				Commands.Transition({Font.GetReference(), {ERHITextureAspect::Color, 0, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
				auto FontView = Commands.CreateShaderResourceView(Font.GetReference(), FRHIViewDesc::CreateTextureSRV());
				auto Sampler = GDynamicRHI->RHICreateSampler(
					FRHISamplerDesc::PointClamp());
				ASSERT_TRUE(FontView);
				ASSERT_TRUE(Sampler);
				const float Projection[4] = {0.5f, 0.5f, -1, -1};
				auto UniformDesc = FRHIBufferCreateDesc::Create(
					"Authored ImGui projection", sizeof(Projection), sizeof(Projection),
					EBufferUsageFlags::UniformBuffer);
				UniformDesc.InitialData = {.Data = Projection, .Size = sizeof(Projection)};
				auto UniformResult = GDynamicRHI->RHICreateBuffer(
					Commands, UniformDesc);
				ASSERT_TRUE(UniformResult);
				auto Uniform = std::move(UniformResult);
				auto UniformView = GDynamicRHI->RHICreateUniformBufferView(
					Uniform.GetReference(), {.Offset = 0, .Size = sizeof(Projection),
						.Type = ERHIBufferViewType::Uniform});
				ASSERT_TRUE(UniformView);
				auto ColorDesc = FRHITextureCreateDesc::Create2D(
					"Authored ImGui target", 4, 4, EPixelFormat::RGBA8_UNORM);
				ColorDesc.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::CPUReadback);
				auto ColorResult = GDynamicRHI->RHICreateTexture(
					Commands, ColorDesc);
				ASSERT_TRUE(ColorResult);
				auto Color = std::move(ColorResult);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
					EPixelFormat::RGBA8_UNORM;
				Pass.ColorRenderTargets[0] = Color.GetReference();
				Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 1, 1);
				FGraphicsPipelineStateInitializer Initializer;
				Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
				Initializer.VertexDeclaration = Declaration.GetReference();
				Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
				Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
				Initializer.BlendState = Durin::RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
				auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState(
					"AuthoredImGui", Initializer);
				ASSERT_TRUE(Pipeline);
                const auto Bind = [&](size_t Stage, std::string_view Name, FRHIResource* Resource) {
                    const auto& Bindings = Map.GetResource()->GetStage(Map.GetShader(Types[Stage])->GetResourceIndex())->Reflection.ResourceBindings;
                    const auto Found = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
                    requiref(Found != Bindings.end(), "Missing ImGui resource");
                    return FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
                        .BindingIndex = Found->BindingIndex, .Type = Found->Type};
                };
                const std::array VertexParameters{Bind(0, "Projection", UniformView.GetReference())};
                const std::array FragmentParameters{Bind(1, "FontTexture", FontView.GetReference()),
                    Bind(1, "FontSampler", Sampler.GetReference())};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({Pass.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "AuthoredImGui");
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetViewport(0, 0, 0, 4, 4, 1);
				Commands.SetScissor(1, 0, 2, 3);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.SetShaderParameters(Vertex.GetReference(), VertexParameters);
				Commands.SetShaderParameters(Fragment.GetReference(), FragmentParameters);
				Commands.Draw({.VertexCount = 6});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				// The synchronous copy follows the draw on the graphics queue.
				FByteBuffer Pixels;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, Color.GetReference(), 0, 0, Pixels));
				ASSERT_TRUE(Signal.IsComplete());
				ASSERT_EQ(Pixels.size(), 4u * 4u * 4u);
				for (size_t Y = 0; Y < 4; ++Y)
				for (size_t X = 0; X < 4; ++X)
				{
					const size_t Index = (Y * 4 + X) * 4;
					const bool bClipped = X < 1 || X >= 3 || Y >= 2;
					const int Expected = bClipped ? 0 : 32;
					EXPECT_LE(std::abs(int(Pixels[Index]) - Expected), 1);
					EXPECT_LE(std::abs(int(Pixels[Index + 1]) - Expected), 1);
					EXPECT_EQ(Pixels[Index + 2], std::byte{255});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}

        });
        FlushRenderingCommands();
    }

	TEST_F(FEditorGridVulkanTests, ReversedZGridRemainsStableAcrossCoplanarRotatedViews)
	{
		auto& Renderer = Rendering->GetRenderer();
		FGridScene OwnedScene{Renderer.CreateScene()};
		auto& Scene = OwnedScene.Scene;

		auto HDRPixels = std::make_shared<Durin::FByteBuffer>();
		auto DefaultExposurePixels = std::make_shared<Durin::FByteBuffer>();
		auto LowExposurePixels = std::make_shared<Durin::FByteBuffer>();
		std::vector<FGPUTimingQueryRHIRef> PostProcessTimingQueries;
		TGuardValue CaptureQueries(GPostProcessTimingQueries, &PostProcessTimingQueries);
		auto PostProcessSampling = RendererSamples::PostProcess.Observe(CapturePostProcessTiming);
		EnqueueRenderCommand("CaptureHDRDisplayContract",
			[HDRPixels](
				FRHICommandListImmediate& CommandList
			) {
				FValidationFrame Frame(CommandList);
				const auto HDRDesc = FRHITextureCreateDesc::Create2D(
										 "HDRPreservationValidation", 1, 1,
										 EPixelFormat::RGBA16_FLOAT
				)
										 .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback);
				FTextureRHIRef HDRTarget =
					GDynamicRHI->RHICreateTexture(CommandList, HDRDesc);
				ASSERT_NE(HDRTarget, nullptr);
				FRHIRenderPassInfo HDRPass{};
				HDRPass.RenderTargetLayout =
					RenderTargetLayouts::MakeScenePostProcessOutput(EPixelFormat::RGBA16_FLOAT);
				HDRPass.ColorRenderTargets[0] = HDRTarget;
				HDRPass.ColorClearValues[0] =
					FClearValueBinding(4.0f, 2.0f, 0.5f, 0.5f);
				CommandList.Transition({HDRPass.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				CommandList.BeginRenderPass(HDRPass, "HDRPreservationValidationPass");
				CommandList.EndRenderPass();
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					CommandList, HDRTarget, 0, 0, *HDRPixels
				));
			}
		);
		FlushRenderingCommands();
		auto CaptureDisplay = [&](const char* Name, float ExposureEV, FByteBuffer& Pixels) {
			FSceneViewInitOptions View;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.bEnableFXAA = false;
			View.Settings.PostProcess.ExposureEV = ExposureEV;
			EXPECT_EQ(RenderPreparedView(Renderer, Durin::FSceneViewFamily(Scene.get(), View), Name, 1, 1, Pixels),
				ERenderViewResult::Success);
		};
		CaptureDisplay("DefaultExposureValidation", 0.0f, *DefaultExposurePixels);
		CaptureDisplay("LowExposureValidation", -2.0f, *LowExposurePixels);
		PostProcessSampling.Stop();
		GPostProcessTimingQueries = nullptr;
		for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
		{
			const bool bReady = PostProcessTimingQueries.size() == 2
								&& std::ranges::all_of(
									PostProcessTimingQueries,
									[](const FGPUTimingQueryRHIRef& Query) {
										return Query->GetResult().State
											   == ERHIGPUTimingResultState::Ready;
									}
								);
			if (bReady) break;
			EnqueueRenderCommand("CaptureHDRDisplayContract",
				[](FRHICommandListImmediate& CommandList) {
					GRenderFrameCounterRenderThread++;
					CommandList.GetExecutor().SubmitBeginFrame();
					CommandList.GetExecutor().SubmitEndFrame();
				}
			);
			FlushRenderingCommands();
		}
		ASSERT_EQ(HDRPixels->size(), 8u);
		auto ReadHalfBits = [&HDRPixels](size_t Channel) {
			const size_t Offset = Channel * 2;
			return std::to_integer<uint16>((*HDRPixels)[Offset])
				   | (std::to_integer<uint16>((*HDRPixels)[Offset + 1]) << 8);
		};
		EXPECT_EQ(ReadHalfBits(0), 0x4400u); // 4.0
		EXPECT_EQ(ReadHalfBits(1), 0x4000u); // 2.0
		EXPECT_EQ(ReadHalfBits(2), 0x3800u); // 0.5
		EXPECT_EQ(ReadHalfBits(3), 0x3800u); // alpha 0.5
		ASSERT_EQ(DefaultExposurePixels->size(), 4u);
		ASSERT_EQ(LowExposurePixels->size(), 4u);
		EXPECT_GT(std::to_integer<uint8>((*DefaultExposurePixels)[0]),
			std::to_integer<uint8>((*LowExposurePixels)[0]) + 10u);
		EXPECT_GT(std::to_integer<uint8>((*DefaultExposurePixels)[0]), 248u);
		EXPECT_GT((*DefaultExposurePixels)[1], (*LowExposurePixels)[1]);
		EXPECT_NEAR(std::to_integer<uint8>((*DefaultExposurePixels)[3]), 128u, 1u);
		EXPECT_NEAR(std::to_integer<uint8>((*LowExposurePixels)[3]), 128u, 1u);
		ASSERT_EQ(PostProcessTimingQueries.size(), 2u);
		for (const FGPUTimingQueryRHIRef& Query : PostProcessTimingQueries)
		{
			const FRHIGPUTimingResult Result = Query->GetResult();
			EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
		}
		PostProcessTimingQueries.clear();
		struct FViewRouteCase
		{
			const char* Name = nullptr;
			uint32 Width = 0;
			uint32 Height = 0;
			float ExposureEV = 0.0f;
			bool bEnableFXAA = false;
		};
		const std::array ViewRouteCases{
			FViewRouteCase{"MainView", 128, 72, 0.0f, false},
			FViewRouteCase{"AuxiliaryView", 64, 64, -2.0f, true},
			FViewRouteCase{"CameraPreview", 80, 45, 1.0f, false},
			FViewRouteCase{"AssetThumbnail", 96, 96, 0.0f, true}
		};
		auto CaptureViewRoute = [&Renderer, &Scene](const FViewRouteCase& Route, const char* ExpectedPass = nullptr) {
			FByteBuffer Pixels;
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = Route.Width;
			View.UnconstrainedViewRect.Height = Route.Height;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.ExposureEV = Route.ExposureEV;
			View.Settings.PostProcess.bEnableFXAA = Route.bEnableFXAA;
			EXPECT_EQ(RenderPreparedView(Renderer, Durin::FSceneViewFamily(Scene.get(), View, {}),
				Route.Name, Route.Width, Route.Height, Pixels, nullptr, ExpectedPass), ERenderViewResult::Success);
			return Pixels;
		};
		std::array<Durin::FByteBuffer, 4> RoutePixels;
		for (size_t Index = 0; Index < ViewRouteCases.size(); ++Index)
		{
			RoutePixels[Index] = CaptureViewRoute(ViewRouteCases[Index], "Scene.ProductionDeferred");
			EXPECT_EQ(RoutePixels[Index].size(), static_cast<size_t>(ViewRouteCases[Index].Width) * ViewRouteCases[Index].Height * 4u);
			ASSERT_GE(RoutePixels[Index].size(), 4u);
			EXPECT_NEAR(std::to_integer<uint8>(RoutePixels[Index][3]), 128u, 1u);
		}
		EXPECT_LT(RoutePixels[1][0], RoutePixels[0][0]);
		EXPECT_GT(RoutePixels[2][2], RoutePixels[0][2]);
		EXPECT_EQ(RoutePixels[3][0], RoutePixels[0][0]);
		EXPECT_EQ(RoutePixels[3][1], RoutePixels[0][1]);
		EXPECT_EQ(RoutePixels[3][2], RoutePixels[0][2]);
		const Durin::FByteBuffer MainAfterOtherViews =
			CaptureViewRoute(ViewRouteCases.front());
		EXPECT_EQ(MainAfterOtherViews, RoutePixels.front());
		FScopedViewTelemetry CaptureTelemetry;
		const std::array<size_t, 5> GBufferRouteOrder{3u, 1u, 2u, 0u, 3u};
		Durin::FByteBuffer FirstThumbnail;
		for (size_t OrderIndex = 0;
			 OrderIndex < GBufferRouteOrder.size(); ++OrderIndex)
		{
			const FViewRouteCase& Route =
				ViewRouteCases[GBufferRouteOrder[OrderIndex]];
			const Durin::FByteBuffer RouteImage =
				CaptureViewRoute(Route);
			EXPECT_EQ(RouteImage.size(), static_cast<size_t>(Route.Width) * Route.Height * 4u);
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferEnabledViews, 1u);
			EXPECT_EQ(GLastViewTelemetry.GBuffer.GBufferAttachmentBytes, GBufferContract::CalculateTargetBytes(Route.Width, Route.Height));
			if (OrderIndex == 0u)
				FirstThumbnail = RouteImage;
			if (OrderIndex + 1u == GBufferRouteOrder.size())
				EXPECT_EQ(RouteImage, FirstThumbnail);
		}

		const FVector3 SimpleElementForward{1.0, 1.0, -0.5};
		uint64 SimpleDraws = 0, GizmoDraws = 0;
		const Durin::FByteBuffer SimpleElementPixels = RenderOverlayCapture(
			Renderer, Scene.get(), SimpleElementForward, false, &SimpleDraws);
		ASSERT_EQ(SimpleElementPixels.size(), 129u * 129u * 4u);
		EXPECT_GT(CountVisiblePixels(SimpleElementPixels), 100u);
		const auto GizmoPixels = RenderOverlayCapture(Renderer, Scene.get(), SimpleElementForward, true, &GizmoDraws);
		ASSERT_EQ(GizmoPixels.size(), SimpleElementPixels.size());
		EXPECT_EQ(GizmoDraws, SimpleDraws + 2); // One X-ray draw and one visible draw for the arrow.
		EXPECT_GT(CountVisiblePixels(GizmoPixels), CountVisiblePixels(SimpleElementPixels));
	}

	TEST_F(FEditorGridVulkanTests, RDGAllocatorDetachesExportsAndReusesTransientDescriptors)
	{
		auto Captures = std::make_shared<std::array<FRDGCapture, 7>>();
		EnqueueRenderCommand("RDGDescriptorReuseContract",
			[Captures](FRHICommandListImmediate& CommandList) {
				FRendererResourceCoordinator Coordinator;
				FRendererRDGAllocator Allocator;
				FTextureRHIRef ExportedTexture;
				FBufferRHIRef ExportedBuffer;
				const std::array<std::string_view, 7> Names{
					"Diagnostic.First", "Diagnostic.Export",
					"Diagnostic.AfterExport", "Diagnostic.Renamed",
					"Diagnostic.ManualRetry", "Diagnostic.ShaderReload",
					"Diagnostic.Released"};
				for (size_t Index = 0; Index < Names.size(); ++Index)
				{
					if (Index == 4)
						Coordinator.Apply_RenderThread(ERendererResourceInvalidationCause::ManualRetry);
					if (Index == 5)
						Coordinator.Apply_RenderThread(ERendererResourceInvalidationCause::ShaderChanged);
					if (Index == 6) Allocator.Release_RenderThread();
					FRDGBuilder Builder;
					Builder.BeginCapture();
					const auto Texture = Builder.CreateTexture(
						FRDGTextureDesc{.Texture =
							FRHITextureCreateDesc::Create2D(Names[Index].data(), 32, 16,
								EPixelFormat::RGBA8_UNORM)
								.SetFlags(ETextureCreateFlags::RenderTargetable)},
						Names[Index]);
					RDGTest::AddPass(Builder, "Write", ERDGPassType::Graphics,
						RDGTest::ColorTarget({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}));
					const auto Buffer = Builder.CreateBuffer(
						FRDGBufferDesc{.Buffer = FRHIBufferDesc(
							64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
					const auto Compute = RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
					if (Index == 1)
					{
						Builder.QueueTextureExtraction(Texture, &ExportedTexture,
							ERHIAccess::ColorAttachmentReadWrite);
						Builder.QueueBufferExtraction(Buffer, &ExportedBuffer,
							ERHIAccess::ComputeShaderReadWrite);
					}

					Builder.Execute(CommandList, &Allocator);

					(*Captures)[Index] = Builder.Capture();
				}
				Allocator.Release_RenderThread();
			});
		FlushRenderingCommands();
		for (const auto& Capture : *Captures)
		{
			ASSERT_EQ(Capture.Resources.size(), 2u);
			EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, 0u);
		}
		EXPECT_EQ((*Captures)[0].Resources[0].AllocationDisposition, "reuse-miss");
		EXPECT_EQ((*Captures)[1].Resources[0].AllocationDisposition, "reuse-hit");
		EXPECT_EQ((*Captures)[0].Resources[0].PhysicalAllocationId,
			(*Captures)[1].Resources[0].PhysicalAllocationId);

		EXPECT_EQ((*Captures)[1].AllocationStatistics.RetainedResources, 0u);
		EXPECT_EQ((*Captures)[1].AllocationStatistics.RetainedBytes, 0u);
		for (size_t Resource = 0; Resource < 2; ++Resource)
		{
			EXPECT_EQ((*Captures)[0].Resources[Resource].PhysicalAllocationId,
				(*Captures)[1].Resources[Resource].PhysicalAllocationId);
			EXPECT_NE((*Captures)[1].Resources[Resource].PhysicalAllocationId,
				(*Captures)[2].Resources[Resource].PhysicalAllocationId);
			EXPECT_EQ((*Captures)[2].Resources[Resource].AllocationDisposition, "reuse-miss");
			EXPECT_EQ((*Captures)[3].Resources[Resource].AllocationDisposition, "reuse-hit");
			EXPECT_EQ((*Captures)[2].Resources[Resource].PhysicalAllocationId,
				(*Captures)[3].Resources[Resource].PhysicalAllocationId);
			for (size_t Index : {4u, 5u})
			{
				EXPECT_EQ((*Captures)[Index].Resources[Resource].AllocationDisposition,
					"reuse-hit");
				EXPECT_EQ((*Captures)[Index].Resources[Resource].PhysicalAllocationId,
					(*Captures)[Index - 1].Resources[Resource].PhysicalAllocationId);
			}
			EXPECT_EQ(Captures->back().Resources[Resource].AllocationDisposition, "reuse-miss");
		}
		for (size_t Index = 2; Index < Captures->size(); ++Index)
		{
			EXPECT_EQ((*Captures)[Index].AllocationStatistics.RetainedResources, 2u);
			EXPECT_EQ((*Captures)[Index].AllocationStatistics.RetainedBytes,
				(*Captures)[0].AllocationStatistics.RetainedBytes);
		}
	}

	TEST_F(FEditorGridVulkanTests, GBufferPipelinesResolveAcrossInvalidation)
	{
		FRendererResourceCoordinator Coordinator;
		auto* MaterialObject = NewObject<DMaterial>();
		ASSERT_TRUE(RequestMaterialRecompile(*MaterialObject));
		FAssetCompilingManager::Get().FinishCompilationForObject(*MaterialObject);
		using namespace RendererPrivate;
		const auto Level = GDynamicRHI->RHIGetCapabilities()->FeatureLevel;
		auto Params = FMaterialPSOPrecacheParams::FromMaterial(*MaterialObject, Level);
		ASSERT_TRUE(Params);
		Params->PreparationConfig = Rendering->GetRenderer().GetSceneRenderPreparationConfig(Level);
		Params->PreparationConfig.Settings.bHybrid = true;
		const auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
		auto CaptureNative = [&](const FVertexFactoryType* Factory) {
			FGraphicsPipelineStateRHIRef Native;
			Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(Factory);
			FPSOPrecacheDataArray Variants;
			Processor->CollectPSOInitializers(*Params, Variants);
			EXPECT_FALSE(Variants.empty());
			if (Variants.empty()) return Native;
			EXPECT_TRUE(PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				const auto& Original = Variants.front().GetGraphicsInitializer();
				EXPECT_EQ(Original.RenderTargetLayout.NumColorRenderTargets, 5u);
				const auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Original.VertexDeclaration->GetElements());
				auto Equivalent = Original;
				Equivalent.VertexDeclaration = Declaration;
				const auto& Caps = GDynamicRHI->RHIGetCapabilities();
				const auto Key = BuildGraphicsPipelineStateKey(Original, Caps);
				EXPECT_TRUE(Key);
				EXPECT_EQ(BuildGraphicsPipelineStateKey(Equivalent, Caps), Key);
				auto PSO = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, Original);
				if (!PSO || PSO->Wait() != ERHIPipelineState::Ready) return false;
				Native = PSO->GetRHIPipeline();
				return true;
			}));
			return Native;
		};
		const auto Invalidate = [&](ERendererResourceInvalidationCause Cause) {
			EnqueueRenderCommand("InvalidateGBufferResources", [&](FRHICommandListImmediate&) {
				Coordinator.Apply_RenderThread(Cause);
			});
			FlushRenderingCommands();
		};
		const auto Static = FStaticMeshBatchBinding::StaticType();
		const auto WarmPipeline = CaptureNative(Static);
		ASSERT_TRUE(WarmPipeline);
		const auto WarmCreations = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations;
		Invalidate(ERendererResourceInvalidationCause::ManualRetry);
		EXPECT_EQ(CaptureNative(Static), WarmPipeline);
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, WarmCreations);
		EXPECT_TRUE(CaptureNative(FSplineMeshBatchBinding::StaticType()));
		Invalidate(ERendererResourceInvalidationCause::ShaderChanged);
		EXPECT_TRUE(CaptureNative(Static));
	}

	TEST_F(FEditorGridVulkanTests, GroundTruthAmbientOcclusionBuildsFullAndHalfResolutionPasses)
	{
		CompileGlobalShaderMap();

		FFullscreenGeometryResources FullscreenGeometry;
		FTextureRHIRef Normals, Surface, Depth;
		FSceneView View;
		View.ViewRect.Width = 65;
		View.ViewRect.Height = 33;
		EnqueueRenderCommand("CreateGTAOInputs",
			[&Normals, &Surface, &Depth](FRHICommandListImmediate& CommandList) {
				FValidationFrame Frame(CommandList);
				const auto ColorDesc = FRHITextureCreateDesc::Create2D(
										   "GTAOInputColor", 65, 33,
										   EPixelFormat::RGBA8_UNORM
				)
										   .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
				const auto DepthDesc = FRHITextureCreateDesc::Create2D(
										   "GTAOInputDepth", 65, 33,
										   EPixelFormat::D32
				)
										   .SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource);
				Normals = RHICreateTexture(ColorDesc);
				Surface = RHICreateTexture(ColorDesc);
				Depth = RHICreateTexture(DepthDesc);
				ASSERT_NE(Normals, nullptr);
				ASSERT_NE(Surface, nullptr);
				ASSERT_NE(Depth, nullptr);
				const FRHITextureSubresourceRange ColorRange{
					ERHITextureAspect::Color, 0, 1, 0, 1
				};
				const FRHITextureSubresourceRange DepthRange{
					ERHITextureAspect::Depth, 0, 1, 0, 1
				};
				CommandList.Transition(std::array{
					FRHITransitionInfo{Normals, ColorRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead},
					FRHITransitionInfo{Surface, ColorRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead},
					FRHITransitionInfo{Depth, DepthRange, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}
				});
			});
		FlushRenderingCommands();
		for (bool bHalf : {true, false})
		{
			const std::optional Request{bHalf ? EGroundTruthAmbientOcclusionQuality::HalfResolution
				: EGroundTruthAmbientOcclusionQuality::FullResolution};
			std::optional<EGroundTruthAmbientOcclusionQuality> Prepared;
			const bool bPrepared = PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				Prepared = PrepareAmbientOcclusion_RenderThread(Commands, FullscreenGeometry, Request);
				return Prepared.has_value();
			});
			EXPECT_TRUE(bPrepared);
			if (!bPrepared) continue;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				FRDGBuilder Graph;
				const auto Import = [&](const FTextureRHIRef& Texture, std::string_view Name) {
					return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				};
				const auto NormalInput = Import(Normals, "GTAO.TestNormals");
				const auto SurfaceInput = Import(Surface, "GTAO.TestSurface");
				const FGBufferGraphOutput GBuffer{
					.Textures = FGBufferTextures{{SurfaceInput, NormalInput, SurfaceInput}},
					.Depth = Import(Depth, "GTAO.TestDepth")};
				FRendererRDGAllocator Allocator;
				FSceneRenderTelemetry Telemetry;
				const auto Output = AddAmbientOcclusionPasses(Graph, Commands,
					{.View = View, .GBuffer = GBuffer, .Allocator = Allocator,
					 .FullscreenGeometry = FullscreenGeometry, .Telemetry = Telemetry, .Extent = {65, 33}, .Prepared = Prepared});
				const auto& Texture = bHalf ? Output.Resolved : Output.Filtered;
				EXPECT_TRUE(Texture);
				if (!Texture) return true;
				FTextureRHIRef Visibility, Selector;
				if (bHalf && Output.Selector)
					Graph.QueueTextureExtraction(Output.Selector->Texture, &Selector, ERHIAccess::GraphicsShaderRead);
				Graph.QueueTextureExtraction(Texture->Texture, &Visibility, ERHIAccess::GraphicsShaderRead);
				Graph.Execute(Commands, &Allocator);

				const auto& Stats = Telemetry.View.AmbientOcclusion;
				EXPECT_TRUE(Visibility);
				if (Visibility)
				{
					EXPECT_EQ(Visibility->GetSizeX(), 65u);
					EXPECT_EQ(Visibility->GetSizeY(), 33u);
					EXPECT_EQ(Visibility->GetFormat(), EPixelFormat::R8_UNORM);
				}
				EXPECT_EQ(Output.Selector != nullptr, bHalf);
				if (bHalf)
				{
					EXPECT_TRUE(Selector);
					if (Selector)
					{
						EXPECT_EQ(Selector->GetSizeX(), 33u);
						EXPECT_EQ(Selector->GetSizeY(), 17u);
					}
				}
				EXPECT_EQ(Stats.GroundTruthAmbientOcclusionEnabledViews, 1u);
				FRDGBuilder MissingInputs;
				FSceneRenderTelemetry FailedTelemetry;
				const auto Failed = AddAmbientOcclusionPasses(MissingInputs, Commands,
					{.View = View, .GBuffer = {}, .Allocator = Allocator,
					 .FullscreenGeometry = FullscreenGeometry, .Telemetry = FailedTelemetry, .Extent = {65, 33}, .Prepared = Prepared});
				EXPECT_FALSE(Failed.Filtered || Failed.Resolved || Failed.Selector);
				MissingInputs.Execute(Commands, &Allocator);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionUnavailableViews, 1u);
				EXPECT_EQ(FailedTelemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 0u);
				Allocator.Release_RenderThread();
				return true;
			});
		}
		PumpValidationFrames([&](FRHICommandListImmediate&) {
			FullscreenGeometry.ReleaseResources_RenderThread();
			Normals = Surface = Depth = nullptr;
			return true;
		});
	}

	TEST_F(FEditorGridVulkanTests, DeferredLightingReusesAndRecreatesVolumeResources)
	{
		CompileGlobalShaderMap();

		FFullscreenGeometryResources FullscreenGeometry;
		FDeferredLightingResources Resources;
		auto PrepareDeferred = [&](bool bLightVolumes) {
			return PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				return DeferredLighting::PrepareResources(Commands, FullscreenGeometry, Resources,
						bLightVolumes);
			});
		};
		EXPECT_TRUE(PrepareDeferred(false));
		EXPECT_FALSE(Resources.VolumeVertices);
		EXPECT_TRUE(PrepareDeferred(true));
		EXPECT_TRUE(Resources.VolumeVertices && Resources.VolumeIndices && Resources.FallbackShadowSampler);
		const auto* Vertices = Resources.VolumeVertices.GetReference();
		const auto* Sampler = Resources.FallbackShadowSampler.GetReference();
		EXPECT_TRUE(PrepareDeferred(true));
		EXPECT_EQ(Resources.VolumeVertices.GetReference(), Vertices);
		EXPECT_EQ(Resources.FallbackShadowSampler.GetReference(), Sampler);

		auto Release = [&] {
			EnqueueRenderCommand("ReleaseDeferredLighting", [&](FRHICommandListImmediate&) {
				Resources = {};
				FullscreenGeometry.ReleaseResources_RenderThread();
			});
			FlushRenderingCommands();
		};
		Release();
		EXPECT_TRUE(PrepareDeferred(true));
		EXPECT_TRUE(Resources.VolumeVertices && Resources.VolumeIndices && Resources.FallbackShadowSampler);
		Release();
	}

	TEST_F(FEditorGridVulkanTests, WindowBackedPresentPreservesDisplaySettingsAcrossResizeAndToggles)
	{
		class FTestApplication final : public FGenericApplication
		{
		public:
			explicit FTestApplication(std::shared_ptr<FGenericWindow> InWindow)
				: Window(std::move(InWindow))
			{
			}

			auto FindWindowByNativeWindowHandle(void* NativeWindowHandle)
				-> std::shared_ptr<FGenericWindow> override
			{
				return Window != nullptr
							   && Window->GetOSNativeWindowHandle() == NativeWindowHandle ?
						   Window :
						   nullptr;
			}

			std::shared_ptr<FGenericWindow> Window;
		};

		Window = MakePlatformWindow();
		auto Definition = std::make_shared<FGenericWindowDefinition>();
		Definition->XDesiredPositionOnScreen = 0.0f;
		Definition->YDesiredPositionOnScreen = 0.0f;
		Definition->WidthDesiredOnScreen = 96.0f;
		Definition->HeightDesiredOnScreen = 64.0f;
		Definition->Title = "HDR display mapping present validation";
		Window->Initialize(Definition);
		ASSERT_NE(Window->GetOSNativeWindowHandle(), nullptr);
		TGuardValue<std::shared_ptr<FGenericApplication>> Application(GApp, std::make_shared<FTestApplication>(Window));

		auto& Renderer = Rendering->GetRenderer();
		FGridScene OwnedScene{Renderer.CreateScene()};
		auto& Scene = OwnedScene.Scene;
		FSceneViewStateReference ViewStateOwner = Renderer.AllocateViewState();
		ASSERT_TRUE(ViewStateOwner.GetReference());
		auto* ViewBorrow = ViewStateOwner.GetReference();

		TRefCountPtr<FRHIViewport> Viewport = GDynamicRHI->RHICreateViewport({
			.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()},
			.SizeX = 96,
			.SizeY = 64,
			.PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM,
			.PresentationPolicy = EViewportPresentationPolicy::FramePaced});
		ASSERT_NE(Viewport, nullptr);
		uint64 RecordedDraws = 0;
		auto RenderPresent = [&Renderer, &Viewport, &Scene, &RecordedDraws, ViewBorrow](
								 uint32 Width,
								 uint32 Height,
								 float ExposureEV,
								 bool bEnableFXAA,
								 bool bEnableContactShadows,
								 bool bEditorAssistance,
								 const char* ExpectedPass = nullptr
							 ) {
			FTextureRHIRef PreparationTarget;
			auto View = MakeGridView({1.0, 1.0, -0.5});
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			View.EditorGrid.bVisible = bEditorAssistance;
			View.State = ViewBorrow;
			View.UnconstrainedViewRect.Width = Width;
			View.UnconstrainedViewRect.Height = Height;
			View.ClearColor = {4.0f, 2.0f, 0.5f, 0.5f};
			View.Settings.PostProcess.ExposureEV = ExposureEV;
			View.Settings.PostProcess.bEnableFXAA = bEnableFXAA;
			View.Settings.DirectionalShadow.bAllowContactShadows = bEnableContactShadows;
			auto Result = ERenderViewResult::RendererResourcesPending;
			PumpValidationFrames([&](FRHICommandListImmediate& Commands) {
				if (!PreparationTarget)
					PreparationTarget = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("PresentPreparation", Width, Height, Viewport->GetFormat())
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
				const auto State = PrepareValidationView(Renderer, Commands,
					Durin::FSceneViewFamily(Scene.get(), View, {}, true), PreparationTarget);
				if (State == ERenderViewResult::RendererResourcesPending) return false;
				if (State != ERenderViewResult::Success)
				{
					Result = ERenderViewResult::RendererResourcesUnavailable;
					return true;
				}
				// Acquiring a swapchain image belongs only to the activated draw frame.
				Commands.BeginDrawingViewport(Viewport, nullptr);
				FTextureRHIRef BackBuffer = GDynamicRHI->RHIGetViewportBackBuffer(Viewport);
				EXPECT_NE(BackBuffer, nullptr);
				if (BackBuffer)
				{
					FSceneViewFamily Family(Scene.get(), View, {}, true);
					Family.bCaptureGraph = true;
					const auto Before = Commands.WaitAndGetNumRecordedDrawCommands();
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, BackBuffer);
					RecordedDraws = Commands.WaitAndGetNumRecordedDrawCommands() - Before;
					Result = Outcome.Result;
					EXPECT_TRUE(Outcome.GraphCapture);
					if (Outcome.GraphCapture)
					{
						const auto& Passes = Outcome.GraphCapture->Passes;
						// A viewport smaller than the swapchain uses the family output path.
						if (ExpectedPass)
						{
							const auto ScopedName = std::format("View[0]/{}", ExpectedPass);
							EXPECT_TRUE(std::ranges::any_of(Passes, [&](const auto& Pass) {
								return Pass.Name == ExpectedPass || Pass.Name == ScopedName;
							})) << ExpectedPass;
						}
						const auto Overlay = std::ranges::find_if(Passes, [](const auto& Pass) {
							return Pass.Name.ends_with("Scene.EditorAssistance");
						});
						EXPECT_EQ(Overlay != Passes.end(), bEditorAssistance);
						if (Overlay != Passes.end()) EXPECT_TRUE(Overlay->bRaster);
					}
				}
				else Result = ERenderViewResult::InvalidOutput;
				Commands.EndDrawingViewport(Viewport, Result == ERenderViewResult::Success, false);
				return true;
			});
			PreparationTarget = nullptr;
			return Result;
		};

		const auto ResizeViewport = [&](uint32 Width, uint32 Height) {
			Window->ReshapeWindow(0, 0, Width, Height);
			GDynamicRHI->RHIResizeViewport(Viewport, Width, Height, false);
			FlushRenderingCommands();
		};
		EXPECT_EQ(RenderPresent(96, 64, 0.0f, false, false, false), ERenderViewResult::Success);
		ResizeViewport(128, 72);
		EXPECT_EQ(RenderPresent(128, 72, -2.0f, true, true, false), ERenderViewResult::Success);
		ResizeViewport(96, 64);
		EXPECT_EQ(RenderPresent(96, 64, 1.0f, false, false, false), ERenderViewResult::Success);
		ResizeViewport(129, 129);
		EXPECT_EQ(RenderPresent(129, 129, 0.0f, true, false, false, "Scene.ProductionDeferred"), ERenderViewResult::Success);
		const auto WithoutGrid = RecordedDraws;
		FScopedViewTelemetry CaptureTelemetry;
		EXPECT_EQ(RenderPresent(129, 129, 0.0f, true, false, true), ERenderViewResult::Success);
		EXPECT_EQ(RecordedDraws, WithoutGrid + 1);

		Viewport = nullptr;
		ViewStateOwner.Destroy();
		FlushRenderingCommands();
	}
} // namespace Durin
