#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "BlendableInterface.h"
#include "DObject/WeakObjectPtr.h"
#include "RHIFeatureLevel.h"

#include "Math/DurinMath.h"
#include "SceneViewStateOwner.h"
#include "SimpleElement.h"
#include "VolumetricCloudView.h"

namespace Durin
{
	class DMaterialInterface;
	class DWorld;
	class FSceneViewStateInterface;
	class FMaterialRenderProxy;
	enum class EMaterialQualityLevel : uint8;
	struct FPostProcessSettings;

	// Selects whether one scene view evaluates material lighting.
	enum class ERenderMode : uint8
	{
		Lit,
		Unlit
	};

	// Selects filled or wireframe primitive rasterization for one scene view.
	enum class ERasterMode : uint8
	{
		Solid,
		Wireframe
	};

	// Selects conservative main-view primitive and grouped-instance frustum classification for one submitted view.
	enum class EViewVisibilityMode : uint8
	{
		Normal,
		FrustumCullingDisabled
	};

	// Selects automatic projected-size LODs or the qualified LOD-0 comparison path.
	enum class EViewLODMode : uint8
	{
		Automatic,
		ForceLOD0
	};

	// Selects native or reduced deterministic GTAO generation for one view.
	enum class EGroundTruthAmbientOcclusionQuality : uint8
	{
		HalfResolution,
		FullResolution,
		Count,
	};

	// Scene projections use reversed Z. Shadow maps own their depth convention.
	inline constexpr float SceneDepthNear = 1.0f;
	inline constexpr float SceneDepthFar = 0.0f;

	// Development-only directional-shadow evidence selected per submitted view.
	enum class EDirectionalShadowDiagnosticMode : uint8
	{
		Lit,
		ShadowDepthCoverage,
		ReceiverUnbiased,
		ReceiverBiased,
		ReceiverNormalOffset,
		TexelGrid,
		BiasContributions,
		Classification,
		FilterFootprint,
		FilterTapValidity,
		FilterDifference,
		CascadeIndex,
		CascadeTransition,
		CascadeCoverage,
		CascadeDifference,
		Count,
	};

	// Selects one deterministic directional-shadow comparison kernel per view.
	enum class EDirectionalShadowFilterQuality : uint8
	{
		Low,
		Medium,
		High,
		Count,
	};

	// Selects the bounded directional-shadow representation prepared for one view.
	enum class EDirectionalShadowCandidate : uint8
	{
		SingleMap,
		ThreeCascades,
		Count,
	};

	// Selects the requested contact-visibility producer for development A/B.
	// Auto preserves the production compute-first policy and fragment fallback.
	enum class EContactShadowRoutePreference : uint8
	{
		Auto,
		Compute,
		Fragment,
		Count,
	};

	// Selects the descending primary key for translucent draws; ties use stable draw identity.
	enum class ETranslucentSortPolicy : uint8
	{
		// Perspective uses distance; orthographic uses signed x-forward view depth.
		Projection,
		Distance,
		ViewDepth,
	};

	struct FSceneViewModeSettings
	{
		ERenderMode RenderMode = ERenderMode::Lit;
		ERasterMode RasterMode = ERasterMode::Solid;
		EViewVisibilityMode VisibilityMode = EViewVisibilityMode::Normal;
		EViewLODMode LODMode = EViewLODMode::Automatic;
		ETranslucentSortPolicy TranslucentSortPolicy = ETranslucentSortPolicy::Projection;
		// Renderer-owned material quality policy. Development captures may disable
		// it per submitted view for exact A/B evidence; normal views keep it on.
		bool bEnableSpecularAA = true;
		bool bEnableOcclusionCulling = true;
		// Restrict water background sampling to taps covered by visible water.
		bool bEnableWaterRefractionMask = false;
	};

	enum class EBloomResolution : uint8 { Half, Quarter };

	struct FPostProcessMaterialNode
	{
		FPostProcessMaterialNode() = default;
		ENGINE_API explicit FPostProcessMaterialNode(DMaterialInterface& Material);
		ENGINE_API FPostProcessMaterialNode(DMaterialInterface& Material, ERHIFeatureLevel Level, EMaterialQualityLevel Quality);
		ENGINE_API auto GetProxy_GameThread() const -> FMaterialRenderProxy*;
		ENGINE_API auto GetMaterial_GameThread() const -> DMaterialInterface*;
		EBlendableLocation Location = EBlendableLocation::BL_SceneColorBeforeBloom;
		int32 Priority = 0;

		bool bIsBlendable = false;
	private:
		FPostProcessMaterialNode(DMaterialInterface& Material, FMaterialRenderProxy* Proxy);
		FWeakObjectPtr Owner;
		uint64 BindingId = 0;
	};

	// A borrow for one ordered submission. Never store this in reusable settings.
	struct FPostProcessMaterialPass
	{
		const FMaterialRenderProxy* Material;
		EBlendableLocation Location = EBlendableLocation::BL_SceneColorBeforeBloom;
		int32 Priority = 0;
	};

	struct FSceneViewPostProcessSettings
	{
		bool bEnableFXAA = true;
		bool bEnableBloom = false;
		EBloomResolution BloomResolution = EBloomResolution::Half;
		// Manual display exposure in EV stops. Renderer canonicalizes non-finite
		// values to zero and clamps authored values to the display contract range.
		float ExposureEV = 0.0f;
		std::vector<FPostProcessMaterialNode> Materials;
	};

	struct FSceneViewDirectionalShadowSettings
	{
		static constexpr uint32 DefaultResolution = 2048;
		static constexpr uint32 MinimumResolution = 256;
		static constexpr uint32 MaximumResolution = 4096;
		static constexpr double DefaultMaxDistance = 256.0;
		static constexpr double MinimumMaxDistance = 1.0;
		static constexpr double MaximumMaxDistance = 4096.0;
		// Square depth-map size shared by all three cascades. Zero restores the default.
		uint32 Resolution = DefaultResolution;
		// Receiver coverage in world units, capped by camera far depth. Invalid
		// values restore the default; finite positive values clamp to the limits.
		double MaxDistance = DefaultMaxDistance;
		EDirectionalShadowDiagnosticMode DiagnosticMode =
			EDirectionalShadowDiagnosticMode::Lit;
		EDirectionalShadowFilterQuality FilterQuality =
			EDirectionalShadowFilterQuality::Medium;
		EDirectionalShadowCandidate Candidate =
			EDirectionalShadowCandidate::ThreeCascades;
		// Screen-space contact-shadow supplement for the selected directional
		// light; enabled only when the directional shadow is prepared.
		bool bEnableContactShadows = false;
		EContactShadowRoutePreference ContactRoutePreference =
			EContactShadowRoutePreference::Auto;
		// Development overlay that visualizes the contact-shadow occlusion.
		bool bShowContactDebug = false;
	};

	struct FSceneViewAmbientOcclusionSettings
	{
		// Indirect-only GTAO for solid Lit views using required deferred opaque
		// ownership. Optional resource failure degrades this factor to white.
		bool bEnabled = true;
		EGroundTruthAmbientOcclusionQuality Quality =
			EGroundTruthAmbientOcclusionQuality::HalfResolution;
	};

	struct FSceneViewVolumetricCloudSettings
	{
		EVolumetricCloudQuality Quality = EVolumetricCloudQuality::High;
		EVolumetricCloudDebugMode DebugMode = EVolumetricCloudDebugMode::Lit;
	};


	// Captures rendering behavior with the view submitted to the render thread.
	// Feature-owned groups keep the immutable snapshot cohesive as capabilities grow.
	struct FSceneViewSettings
	{
		FSceneViewModeSettings Mode;
		FSceneViewPostProcessSettings PostProcess;
		FSceneViewDirectionalShadowSettings DirectionalShadow;
		FSceneViewAmbientOcclusionSettings AmbientOcclusion;
		FSceneViewVolumetricCloudSettings VolumetricCloud;
	};

	// Development-only visualization sourced from the qualified GBuffer and
	// written into HDR Scene Color before the normal display transform.
	enum class EGBufferDebugMode : uint8
	{
		Disabled,
		Material,
		ShadingNormal,
		GeometricNormal,
		Surface,
		Emissive,
		Flags,
		Depth,
		ViewPosition,
		ReconstructionError,
		MaterialInputs,
		ModelData,
		Count,
	};

	// Development-only component views written into the isolated deferred HDR
	// qualification target. They never replace production Scene Color.
	enum class EDeferredDirectionalDebugMode : uint8
	{
		Disabled,
		DecodedMaterial,
		Directional,
		Local,
		Environment,
		Emissive,
		Alpha,
		Final,
		Count,
	};

	enum class EGroundTruthAmbientOcclusionDebugMode : uint8
	{
		Disabled,
		Raw,
		Confidence,
		Filtered,
		FinalFactor,
		Count,
	};

	struct FSceneViewRenderOptions
	{
		// Explicit per-view opt-in for production async-compute scheduling.
		// Eligible passes still fall back to the graphics queue when the backend
		// or execution allocator cannot provide an independent compute queue.
		bool bEnableAsyncCompute = false;
		// Opt in to dependency-proven transient backing aliasing on capable backends.
		bool bEnableTransientAliasing = false;
		// Explicit pilot opt-in. Unsupported capabilities or preparation failures
		// deterministically retain the direct GBuffer submission path.
		bool bEnableGPUCulling = false;
		// CPU command merging is independent of GPU visibility selection.
		bool bEnableDynamicInstancing = true;
		// Supported development visualization written into HDR Scene Color.
		EGBufferDebugMode GBufferDebugMode = EGBufferDebugMode::Disabled;
		// Supported isolated deferred component visualization.
		EDeferredDirectionalDebugMode DeferredDirectionalDebugMode =
			EDeferredDirectionalDebugMode::Disabled;
		// Supported isolated ambient-occlusion visualization.
		EGroundTruthAmbientOcclusionDebugMode
			GroundTruthAmbientOcclusionDebugMode =
				EGroundTruthAmbientOcclusionDebugMode::Disabled;
		// Conservative prior-frame depth admission for persistent main views.
		bool bEnableOcclusionHistory = true;
		// Deferred local lights fall back to the clustered grid when volumes are disabled.
		bool bEnableLocalLightVolumes = true;
		bool bAllowVolumetricCloudCompute = true;
		bool bEnableWaterReflections = true;
	};

	// Identifies a procedural editor-assistance shape rendered over a scene view.
	enum class EViewOverlayShape : uint8
	{
		Arrow,
		Axis,
		Plane,
		Ring,
		Box
	};

	// Describes a transformed procedural overlay primitive in world space.
	struct FViewOverlayPrimitive
	{
		EViewOverlayShape Shape = EViewOverlayShape::Box;
		FMatrix LocalToWorld{1.0};
		FVector4f Color{1.0f};
	};

	// Configures the editor grid plane and its distance-based presentation.
	struct FViewEditorGrid
	{
		bool bVisible = false;
		double Height = 0.0;
		float FadeDistance = 10000.0f;
		FVector4f MinorColor{0.45f, 0.45f, 0.45f, 0.12f};
		FVector4f MajorColor{0.55f, 0.55f, 0.55f, 0.28f};
		FVector4f AxisXColor{1.0f, 0.28f, 0.28f, 0.8f};
		FVector4f AxisYColor{0.28f, 0.9f, 0.38f, 0.8f};
	};

	// Pixel coordinates relative to the top-left corner of the render target.
	struct FSceneViewRect
	{
		uint32 X = 0, Y = 0, Width = 0, Height = 0;
		auto operator==(const FSceneViewRect&) const -> bool = default;
	};

	struct FSceneViewFamily;
	struct FSceneView;

	// Camera and drawing inputs shared by initialization options and the constructed view.
	struct FSceneViewParameters
	{
		// Negative selects elapsed real time; nonnegative freezes material animation for captures.
		double MaterialTimeSeconds = -1.0;
		// Explicitly rejects continuity for this submission without guessing from motion.
		bool bDiscardHistory = false;
		FMatrix ViewMatrix{1.0};
		FMatrix ProjectionMatrix{1.0};
		FVector3 ViewLocation{0.0};
		uint8 ViewLightingChannelMask = 1;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		double NearClipDistance = 0.1;
		double FarClipDistance = 500000.0;
		// Horizontal radial distance policy; the transition ends before the projection far plane.
		double ViewFadeStart = 180000.0;
		double ViewRenderDistance = 200000.0;
		FVector4f ClearColor{0.0f, 0.0f, 0.0f, 1.0f};
		// Zero means fill the output target; positive values are fitted and centered by the renderer.
		float AspectRatioConstraint = 0.0f;
		FSceneViewSettings Settings;
		FViewEditorGrid EditorGrid;
		std::vector<FViewOverlayPrimitive> OverlayPrimitives;
		FSimpleElementViewSubmission SimpleElements;
	};

	struct FSceneViewInitOptions : FSceneViewParameters
	{
		// Borrowed only while constructing this view on the game thread.
		const DWorld* PostProcessWorld = nullptr;
		FSceneViewStateInterface* State = nullptr;
		const FPostProcessSettings* CameraPostProcessSettings = nullptr;
		float CameraPostProcessBlendWeight = 1.f;
		FSceneViewInitOptions() = default;
		explicit FSceneViewInitOptions(FSceneViewFamily& Family) : ViewFamily(&Family) {}

		FSceneViewFamily* ViewFamily = nullptr;
		// Direct renderer submissions can supply just a history ID when State is null.
		FSceneViewStateId ViewState{};
		FSceneViewRect UnconstrainedViewRect{};
		// Some capture cameras supply an independent world-to-clip transform.
		std::optional<FMatrix> ViewProjectionMatrixOverride;
	};

	struct FSceneView : FSceneViewParameters
	{
		// Editor previews may pin a quality permutation independently of global settings.
		std::optional<EMaterialQualityLevel> MaterialQualityOverride;
		FSceneView() = default;
		ENGINE_API explicit FSceneView(FSceneViewInitOptions InitOptions);
		ENGINE_API auto OverridePostProcessSettings(const FPostProcessSettings& Src, float Weight = 1.f,
			bool bAllowBlendables = true) -> void;

		// Resolve after the last GT edit, immediately before queuing this view.
		ENGINE_API void ResolvePostProcessMaterials_GameThread();
		auto GetPostProcessMaterials() const -> std::span<const FPostProcessMaterialPass> { return PostProcessMaterials; }

		FSceneViewStateId ViewStateId;
		FMatrix ViewProjectionMatrix{1.0};
		FSceneViewRect UnconstrainedViewRect; // Assigned output region, including aspect-ratio bars.
		FSceneViewRect ViewRect;              // Fitted region used for scene rendering.
		ENGINE_API auto SetViewRectangle(FSceneViewRect OutputRect) -> void;

		auto GetFeatureLevel() const -> ERHIFeatureLevel { return FeatureLevel; }
		// GPU world positions are relative to this view's double-precision ViewLocation.
		[[nodiscard]] auto TranslateWorldPosition(const FVector3& Position) const -> FVector3
		{
			return Position - ViewLocation;
		}

		[[nodiscard]] auto GetTranslatedLocalToWorld(const FMatrix& LocalToWorld) const -> FMatrix
		{
			return Math::TranslationMatrix(-ViewLocation) * LocalToWorld;
		}

		[[nodiscard]] auto GetTranslatedWorldToView() const -> FMatrix
		{
			return ViewMatrix * Math::TranslationMatrix(ViewLocation);
		}

		[[nodiscard]] auto GetTranslatedWorldToClip() const -> FMatrix
		{
			return ProjectionMatrix * GetTranslatedWorldToView();
		}

	private:
		friend class DMaterialInterface;
		void ApplyPostProcessing(const FSceneViewInitOptions& Options);
		// Scoped to world and camera overrides during construction.
		FSceneViewStateInterface* State = nullptr;
		std::vector<FPostProcessMaterialPass> PostProcessMaterials;
	};
} // namespace Durin
