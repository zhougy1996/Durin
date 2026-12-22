#pragma once

#include "CoreMinimal.h"

#include "SceneView.h"
#include "SceneViewStateReference.h"
#include "DObject/ObjectKey.h"
#include "DObject/StrongObjectPtr.h"
#include "Materials/MaterialInstance.h"
#include "Renderers/SceneOcclusion.h"
#include "RendererAPI.h"

namespace Durin
{
	class FScene;

	inline constexpr uint64 SceneViewStateInactiveFrameThreshold = 120;

	// Explains why committed metadata cannot be consumed as valid history.
	enum class ESceneViewDiscontinuity : uint16
	{
		None = 0,
		MissingState = 1 << 0,
		FirstUse = 1 << 1,
		ExplicitCameraCut = 1 << 2,
		SceneChange = 1 << 3,
		OutputExtentChange = 1 << 4,
		ViewportRectChange = 1 << 5,
		ProjectionChange = 1 << 6,
		InactiveGapExpiry = 1 << 8,
		DeviceInvalidation = 1 << 9,
		ManualInvalidation = 1 << 10,
		DuplicateSubmission = 1 << 11,
	};

	constexpr auto operator|(
		ESceneViewDiscontinuity Left,
		ESceneViewDiscontinuity Right
	) -> ESceneViewDiscontinuity
	{
		return static_cast<ESceneViewDiscontinuity>(
			static_cast<uint16>(Left) | static_cast<uint16>(Right)
		);
	}

	constexpr auto operator|=(
		ESceneViewDiscontinuity& Left,
		ESceneViewDiscontinuity Right
	) -> ESceneViewDiscontinuity&
	{
		Left = Left | Right;
		return Left;
	}

	constexpr auto HasAnyViewDiscontinuity(
		ESceneViewDiscontinuity Value,
		ESceneViewDiscontinuity Mask
	) -> bool
	{
		return (static_cast<uint16>(Value) & static_cast<uint16>(Mask)) != 0;
	}

	// Fitted camera metadata published together with the cloud history texture.
	struct FSceneViewTemporalMetadata
	{
		FMatrix ProjectionMatrix{1.0};
		FMatrix ViewProjectionMatrix{1.0};
		FSceneViewRect ViewRect;
		uint32 OutputWidth = 0;
		uint32 OutputHeight = 0;
		const FScene* Scene = nullptr;
	};

	// Immutable cloud reconstruction context paired with the published history.
	struct FSceneViewTemporalContext
	{
		FMatrix PreviousViewProjectionMatrix{1.0};
		uint32 OutputWidth = 0;
		uint32 OutputHeight = 0;
		uint64 RenderFrame = 0;
		uint64 PreviousRenderFrame = 0;
		uint64 SuccessfulSequence = 0;
		uint64 FrameGap = 0;
		ESceneViewDiscontinuity Discontinuities =
			ESceneViewDiscontinuity::None;
		bool bHistoryValid = false;
	};

	// Cloud-owned texture and camera history. Publish after cloud reconstruction;
	// later view failures cannot revoke it. Only camera metadata is staged.
	struct FVolumetricCloudViewHistory
	{
		RENDERER_API auto Begin(
			const FSceneViewTemporalMetadata& Current,
			uint64 RenderFrame,
			bool bDiscardHistory
		) -> FSceneViewTemporalContext;
		RENDERER_API auto Invalidate(ESceneViewDiscontinuity Cause) -> void;
		auto GetSuccessfulSequence() const -> uint64 { return SuccessfulSequence; }
		auto IsSubmissionActive() const -> bool { return Pending.has_value(); }

		uint64 CommittedPolicyKey = 0;
		uint64 CommittedCloudKey = 0;
		FTextureRHIRef CommittedTexture;
		FTextureRHIRef SpareTexture;

		[[nodiscard]] RENDERER_API auto CanReproject(uint64 PolicyKey, uint64 CloudKey, uint32 Width, uint32 Height) const -> bool;
		// A null texture explicitly clears history after a successful spatial-only pass.
		RENDERER_API auto Publish(FTextureRHIRef Texture, uint64 PolicyKey, uint64 CloudKey) -> void;
		RENDERER_API auto Abort() -> void;
		RENDERER_API auto Reset() -> void;
		[[nodiscard]] RENDERER_API auto GetRetainedBytes() const -> uint64;

	private:
		std::optional<FSceneViewTemporalMetadata> Committed;
		std::optional<FSceneViewTemporalMetadata> Pending;
		uint64 LastSuccessfulRenderFrame = 0;
		uint64 PendingRenderFrame = 0;
		uint64 SuccessfulSequence = 0;
		ESceneViewDiscontinuity PendingInvalidation =
			ESceneViewDiscontinuity::None;
	};

	struct FRendererModuleState;
	struct FRendererResources;

	// One stream. Only the game thread touches material slots and only the render thread touches history.
	class FSceneViewState final : public FSceneViewStateInterface
	{
	public:
		static RENDERER_API auto Resolve_RenderThread(FSceneViewStateInterface* Borrow,
			const FRendererResources& Resources) -> FSceneViewState*;
		RENDERER_API void Destroy() override;
		auto GetConcreteViewState() -> FSceneViewState* override { return this; }
		RENDERER_API void OnStartPostProcessing(const DWorld*) override;
		RENDERER_API void ClearMIDPool() override;
		RENDERER_API auto GetReusableMID(DMaterialInterface&) -> DMaterialInstanceDynamic* override;

		// Held from visibility collection through graph execution, even without clouds.
		auto TryBeginSubmission() -> bool { return !std::exchange(bSubmissionActive, true); }
		auto IsSubmissionActive() const -> bool { return bSubmissionActive; }
		auto EndSubmission() -> void
		{
			check(bSubmissionActive);
			VolumetricCloudHistory.Abort();
			bSubmissionActive = false;
		}

		auto Invalidate(ESceneViewDiscontinuity Cause) -> void
		{
			VolumetricCloudHistory.Invalidate(Cause);
			if (HasAnyViewDiscontinuity(Cause, ESceneViewDiscontinuity::DeviceInvalidation)) HZBOcclusionTester = {};
			else HZBOcclusionTester.Invalidate();
		}
		auto GetVolumetricCloudHistory() -> FVolumetricCloudViewHistory&
		{
			return VolumetricCloudHistory;
		}

		FHZBOcclusionTester HZBOcclusionTester;

	private:
		friend class FRendererModule;
		struct FSlot
		{
			TStrongObjectPtr<DMaterialInstanceDynamic> Instance;
			std::weak_ptr<const FMaterialShaderMap> Program;
		};

		FRendererModuleState* OwnerModule = nullptr;
		FObjectKey World;
		std::vector<FSlot> MIDPool;
		size_t MIDUsedCount = 0;

		bool bSubmissionActive = false;
		FVolumetricCloudViewHistory VolumetricCloudHistory;
	};

	RENDERER_API auto BuildSceneViewTemporalMetadata(
		const FSceneView& View,
		const FScene* Scene,
		uint32 OutputWidth,
		uint32 OutputHeight
	) -> FSceneViewTemporalMetadata;
} // namespace Durin
