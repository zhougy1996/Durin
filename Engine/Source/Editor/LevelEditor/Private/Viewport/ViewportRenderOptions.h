#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"

namespace Durin::LevelEditor
{
	// Separates non-mutating render inspection from editor camera and scene mutation authority.
	struct FViewportToolbarCapabilities
	{
		bool bCanEditCamera = false;
		bool bCanEditScene = false;
		bool bCanEditRenderSettings = true;
		bool bCanToggleCollision = false;
		bool bTargetsPlayWindow = false;
		auto operator==(const FViewportToolbarCapabilities&) const -> bool = default;
	};

	inline auto ResolveViewportToolbarCapabilities(
		bool bReadOnly,
		bool bPlaying,
		bool bPlayingInNewWindow) -> FViewportToolbarCapabilities
	{
		const bool bCanMutateEditor = !bReadOnly && !bPlaying;
		return {
			.bCanEditCamera = bCanMutateEditor,
			.bCanEditScene = bCanMutateEditor,
			.bCanEditRenderSettings = true,
			.bCanToggleCollision = !bReadOnly || bPlaying,
			.bTargetsPlayWindow = bPlaying && bPlayingInNewWindow,
		};
	}

	namespace RenderOptions
	{
		inline auto ResetDebugViews(FSceneViewSettings& Settings) -> void
		{
			Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Lit;
			Settings.DirectionalShadow.ContactRoutePreference = EContactShadowRoutePreference::Auto;
			Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Lit;
		}

		template<typename T>
		struct TViewportModeOption
		{
			T Value;
			const char* Label;
		};

		inline constexpr std::array RenderModeOptions = {
			TViewportModeOption{ERenderMode::Lit, "Lit"},
			TViewportModeOption{ERenderMode::Unlit, "Unlit"}
		};

		inline constexpr std::array RasterModeOptions = {
			TViewportModeOption{ERasterMode::Solid, "Solid"},
			TViewportModeOption{ERasterMode::Wireframe, "Wireframe"}
		};

		inline constexpr std::array DirectionalShadowQualityOptions = {
			TViewportModeOption{EDirectionalShadowFilterQuality::Low, "Low"},
			TViewportModeOption{EDirectionalShadowFilterQuality::Medium, "Medium (Default)"},
			TViewportModeOption{EDirectionalShadowFilterQuality::High, "High"}
		};

		inline constexpr std::array ContactShadowRouteOptions = {
			TViewportModeOption{EContactShadowRoutePreference::Auto, "Auto (Compute Preferred)"},
			TViewportModeOption{EContactShadowRoutePreference::Compute, "Compute Only"},
			TViewportModeOption{EContactShadowRoutePreference::Fragment, "Fragment Only"}
		};

		inline constexpr std::array GroundTruthAmbientOcclusionQualityOptions = {
			TViewportModeOption{EGroundTruthAmbientOcclusionQuality::HalfResolution, "Half Resolution"},
			TViewportModeOption{EGroundTruthAmbientOcclusionQuality::FullResolution, "Full Resolution"}
		};

		inline constexpr std::array BloomResolutionOptions = {
			TViewportModeOption{EBloomResolution::Half, "Half Resolution"},
			TViewportModeOption{EBloomResolution::Quarter, "Quarter Resolution"}
		};

		inline constexpr std::array VolumetricCloudQualityOptions = {
			TViewportModeOption{EVolumetricCloudQuality::Performance, "Performance"},
			TViewportModeOption{EVolumetricCloudQuality::High, "High (Default)"},
			TViewportModeOption{EVolumetricCloudQuality::Epic, "Epic"},
			TViewportModeOption{EVolumetricCloudQuality::Reference, "Reference"}
		};

		inline constexpr std::array DirectionalShadowBiasDiagnosticOptions = {
			TViewportModeOption{EDirectionalShadowDiagnosticMode::ShadowDepthCoverage, "Shadow Depth Coverage"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::ReceiverUnbiased, "Receiver Unbiased"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::ReceiverBiased, "Receiver Biased"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::ReceiverNormalOffset, "Receiver Normal Offset"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::TexelGrid, "Texel Grid"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::BiasContributions, "Bias Contributions"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::Classification, "Classification"}
		};

		inline constexpr std::array DirectionalShadowFilterDiagnosticOptions = {
			TViewportModeOption{EDirectionalShadowDiagnosticMode::FilterFootprint, "Filter Footprint"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::FilterTapValidity, "Filter Tap Validity"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::FilterDifference, "Filter Difference"}
		};

		inline constexpr std::array DirectionalShadowCascadeDiagnosticOptions = {
			TViewportModeOption{EDirectionalShadowDiagnosticMode::CascadeIndex, "Cascade Index"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::CascadeTransition, "Cascade Transition"}
		};

		template<typename T, size_t Size>
		auto GetModeLabel(T CurrentMode, const std::array<TViewportModeOption<T>, Size>& Options,
			const char* Fallback = "Unknown") -> const char*
		{
			for (const TViewportModeOption<T>& Option : Options)
			{
				if (Option.Value == CurrentMode) return Option.Label;
			}
			return Fallback;
		}

		inline constexpr std::array ResolutionOptions = {
			TViewportModeOption<uint32>{256, "256"},
			TViewportModeOption<uint32>{512, "512"},
			TViewportModeOption<uint32>{1024, "1024"},
			TViewportModeOption<uint32>{2048, "2048 (Default)"},
			TViewportModeOption<uint32>{4096, "4096"}
		};

		inline constexpr std::array CascadeLimits = {
			TViewportModeOption<uint32>{1, "1"},
			TViewportModeOption<uint32>{2, "2"},
			TViewportModeOption<uint32>{3, "3 (Default)"}
		};

		inline constexpr std::array ShadowGeneralOptions = {
			TViewportModeOption{EDirectionalShadowDiagnosticMode::Lit, "Off"},
			TViewportModeOption{EDirectionalShadowDiagnosticMode::ContactShadowContribution, "Contact Shadow Contribution"}
		};

		inline constexpr std::array CloudDebugOptions = {
			TViewportModeOption{EVolumetricCloudDebugMode::Lit, "Off"},
			TViewportModeOption{EVolumetricCloudDebugMode::Radiance, "Cloud Radiance"},
			TViewportModeOption{EVolumetricCloudDebugMode::Transmittance, "Transmittance"},
			TViewportModeOption{EVolumetricCloudDebugMode::TemporalStatus, "Temporal Status"},
			TViewportModeOption{EVolumetricCloudDebugMode::ShadowVisibility, "Shadow Visibility"}
		};
	}
}
