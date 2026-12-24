#include "Renderers/DirectionalShadowView.h"

#include "SceneViewProjection.h"

#include "Math/Box.h"
#include "Math/Operations.h"
#include "RHIResources.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "SceneInfo.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/MeshPassProcessor.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	auto PrepareDirectionalShadowFilter(
		EDirectionalShadowFilterQuality Quality) -> FDirectionalShadowFilter
	{
		FDirectionalShadowFilter Result;
		switch (Quality)
		{
		case EDirectionalShadowFilterQuality::Low:
			break;
		case EDirectionalShadowFilterQuality::Medium:
			Result.Quality = Quality;
			Result.ComparisonOperations = 9;
			Result.GuardTexels = DirectionalShadowMediumGuardTexels;
			Result.FootprintRadiusTexels = 1.5f;
			break;
		case EDirectionalShadowFilterQuality::High:
			Result.Quality = Quality;
			Result.ComparisonOperations = 25;
			Result.GuardTexels = DirectionalShadowHighGuardTexels;
			Result.FootprintRadiusTexels = 2.5f;
			break;
		default:
			Result.bUsedInvalidQualityFallback = true;
			break;
		}
		return Result;
	}

	auto CalculateDirectionalShadowBias(
		const FVector2& TexelWorldSize,
		const FDirectionalLightShadowBiasSettings& Settings) -> FDirectionalShadowBias
	{
		FDirectionalShadowBias Result;
		const double Texel = std::max(TexelWorldSize.x, TexelWorldSize.y);
		if (!std::isfinite(Texel) || Texel <= 0.0)
		{
			Result.bUsedFallback = true;
			return Result;
		}
		Result.RasterConstant = static_cast<float>(
			std::clamp(1.0 + 2.0 * Texel, 1.0, 1.5));
		Result.RasterSlope = static_cast<float>(
			std::clamp(1.25 + Texel, 1.25, 2.0));
		Result.RasterClamp = static_cast<float>(
			std::clamp(2.0 + 8.0 * Texel, 2.0, 4.0));
		const auto Strength = [&Result](float Value, float Default) {
			if (std::isfinite(Value)) return std::clamp(Value, 0.0f, 4.0f);
			Result.bUsedFallback = true;
			return Default;
		};
		const float Depth = Strength(Settings.Depth, 1.0f);
		Result.RasterConstant *= Depth;
		Result.RasterSlope *= Strength(Settings.Slope, 1.0f);
		Result.ComparisonDepth = DirectionalShadowComparisonDepthBias * Depth;
		const double RequestedNormal = Texel * Strength(Settings.Normal, 0.0f);
		const double NormalLimit = std::min(0.75 * Texel,
			static_cast<double>(DirectionalShadowMaximumNormalOffset));
		Result.NormalWorld = static_cast<float>(std::min(RequestedNormal, NormalLimit));
		Result.bTotalClamped = RequestedNormal > NormalLimit;
		Result.NormalizedRasterSeparation = std::clamp(
			(Result.RasterConstant + Result.RasterSlope) / 8.0f, 0.0f, 1.0f);
		return Result;
	}

	namespace
	{
		inline constexpr double MatrixEpsilon = 1.0e-8;
		inline constexpr double ParallelAxisEpsilon = 1.0e-4;
		inline constexpr double BoundsContactEpsilon = 1.0e-9;

		auto SetRow(FMatrix& Matrix, uint32 Row, const FVector4& Value) -> void
		{
			Matrix[0][Row] = Value.x;
			Matrix[1][Row] = Value.y;
			Matrix[2][Row] = Value.z;
			Matrix[3][Row] = Value.w;
		}

		auto IsPerspectiveProjection(const FMatrix& Projection) -> bool
		{
			return Math::IsFinite(Projection)
				&& std::abs(Projection[0][3]) > MatrixEpsilon
				&& std::abs(Projection[1][3]) <= MatrixEpsilon
				&& std::abs(Projection[2][3]) <= MatrixEpsilon
				&& std::abs(Projection[3][3]) <= MatrixEpsilon;
		}

		auto IsOrthographicProjection(const FMatrix& Projection) -> bool
		{
			return Math::IsFinite(Projection)
				&& std::abs(Projection[0][3]) <= MatrixEpsilon
				&& std::abs(Projection[1][3]) <= MatrixEpsilon
				&& std::abs(Projection[2][3]) <= MatrixEpsilon
				&& std::abs(Projection[3][3]) > MatrixEpsilon;
		}

		auto TryTransformPoint(
			const FMatrix& Matrix, const FVector4& Point, FVector3& Out) -> bool
		{
			FVector4 Value = Matrix * Point;
			if (!Math::IsFinite(Value) || std::abs(Value.w) <= MatrixEpsilon)
				return false;
			Value /= Value.w;
			Out = FVector3(Value);
			return Math::IsFinite(Out);
		}

		struct FReceiverFrustum
		{
			bool bPerspective = false;
			double NearDepth = 0.0;
			double FarDepth = 0.0;
			double FittedFarDepth = 0.0;
			FVector4 DepthTransform{0.0};
			std::array<FVector3, 8> Corners{};
		};

		auto GetRow(const FMatrix& Matrix, uint32 Row) -> FVector4
		{
			return {Matrix[0][Row], Matrix[1][Row], Matrix[2][Row], Matrix[3][Row]};
		}

		auto TryBuildReceiverFrustum(
			const FSceneView& View, double MaxDistance, FReceiverFrustum& OutFrustum) -> bool
		{
			const bool bPerspective = IsPerspectiveProjection(View.ProjectionMatrix);
			if (!bPerspective && !IsOrthographicProjection(View.ProjectionMatrix))
				return false;
			if (!Math::IsFinite(View.ViewMatrix)) return false;
			FMatrix ClipToWorld;
			if (!Math::TryInverse(
					View.ViewProjectionMatrix, ClipToWorld, MatrixEpsilon))
				return false;
			OutFrustum.bPerspective = bPerspective;
			OutFrustum.DepthTransform = GetRow(View.ViewMatrix, 0);
			const double NearDeviceDepth =
				SceneDepthNear;
			const double FarDeviceDepth =
				SceneDepthFar;
			double NearMinimum = std::numeric_limits<double>::max();
			double NearMaximum = std::numeric_limits<double>::lowest();
			double FarMinimum = std::numeric_limits<double>::max();
			double FarMaximum = std::numeric_limits<double>::lowest();
			for (uint32 Corner = 0; Corner < 4; ++Corner)
			{
				const double X = (Corner & 1u) != 0 ? 1.0 : -1.0;
				const double Y = (Corner & 2u) != 0 ? 1.0 : -1.0;
				if (!TryTransformPoint(
						ClipToWorld, FVector4(X, Y, NearDeviceDepth, 1.0),
						OutFrustum.Corners[Corner])
					|| !TryTransformPoint(
						ClipToWorld, FVector4(X, Y, FarDeviceDepth, 1.0),
						OutFrustum.Corners[Corner + 4]))
					return false;
				const FVector4 NearView = View.ViewMatrix
					* FVector4(OutFrustum.Corners[Corner], 1.0);
				const FVector4 FarView = View.ViewMatrix
					* FVector4(OutFrustum.Corners[Corner + 4], 1.0);
				if (!Math::IsFinite(NearView) || !Math::IsFinite(FarView)) return false;
				NearMinimum = std::min(NearMinimum, NearView.x);
				NearMaximum = std::max(NearMaximum, NearView.x);
				FarMinimum = std::min(FarMinimum, FarView.x);
				FarMaximum = std::max(FarMaximum, FarView.x);
			}
			const double Scale = std::max({1.0, std::abs(NearMinimum),
				std::abs(NearMaximum), std::abs(FarMinimum), std::abs(FarMaximum)});
			if (!std::isfinite(NearMinimum) || !std::isfinite(FarMinimum)
				|| NearMinimum <= MatrixEpsilon
				|| FarMinimum <= NearMaximum + MatrixEpsilon
				|| NearMaximum - NearMinimum > Scale * 1.0e-6
				|| FarMaximum - FarMinimum > Scale * 1.0e-6)
				return false;
			OutFrustum.NearDepth = (NearMinimum + NearMaximum) * 0.5;
			OutFrustum.FittedFarDepth = (FarMinimum + FarMaximum) * 0.5;
			OutFrustum.FarDepth = std::min(
				OutFrustum.FittedFarDepth, MaxDistance);
			if (OutFrustum.FarDepth <= OutFrustum.NearDepth + MatrixEpsilon)
				return false;
			return true;
		}

		auto TryBuildLegacyReceiverCorners(
			const FSceneView& View,
			double MaxDistance,
			std::array<FVector3, 8>& OutCorners) -> bool
		{
			const bool bPerspective = IsPerspectiveProjection(View.ProjectionMatrix);
			if (!bPerspective && !IsOrthographicProjection(View.ProjectionMatrix))
				return false;
			FMatrix ClipToWorld;
			if (!Math::TryInverse(
					View.ViewProjectionMatrix, ClipToWorld, MatrixEpsilon)) return false;
			const double NearDeviceDepth =
				SceneDepthNear;
			const double FarDeviceDepth =
				SceneDepthFar;
			for (uint32 Corner = 0; Corner < 4; ++Corner)
			{
				const double X = (Corner & 1u) != 0 ? 1.0 : -1.0;
				const double Y = (Corner & 2u) != 0 ? 1.0 : -1.0;
				if (!TryTransformPoint(ClipToWorld,
						FVector4(X, Y, NearDeviceDepth, 1.0), OutCorners[Corner])
					|| !TryTransformPoint(ClipToWorld,
						FVector4(X, Y, FarDeviceDepth, 1.0), OutCorners[Corner + 4]))
					return false;
				const FVector3 Origin = bPerspective
					? View.ViewLocation : OutCorners[Corner];
				const FVector3 Delta = OutCorners[Corner + 4] - Origin;
				const double Length = Math::Length(Delta);
				if (!Math::IsFinite(Origin) || !Math::IsFinite(Delta)
					|| !std::isfinite(Length) || Length <= MatrixEpsilon) return false;
				const double ClampedLength = std::min(
					Length, MaxDistance);
				OutCorners[Corner + 4] = Origin
					+ Delta * (ClampedLength / Length);
			}
			return true;
		}

		auto BuildReceiverSlice(
			const FReceiverFrustum& Frustum,
			double NearDepth,
			double FarDepth,
			std::array<FVector3, 8>& OutCorners) -> bool
		{
			for (uint32 Corner = 0; Corner < 4; ++Corner)
			{
				const FVector3& FullNear = Frustum.Corners[Corner];
				const FVector3& FullFar = Frustum.Corners[Corner + 4];
				const double Denominator =
					Frustum.FittedFarDepth - Frustum.NearDepth;
				if (!std::isfinite(Denominator) || Denominator <= MatrixEpsilon)
					return false;
				const double NearAlpha = (NearDepth - Frustum.NearDepth) / Denominator;
				const double FarAlpha = (FarDepth - Frustum.NearDepth) / Denominator;
				OutCorners[Corner] = FullNear + (FullFar - FullNear) * NearAlpha;
				OutCorners[Corner + 4] = FullNear + (FullFar - FullNear) * FarAlpha;
				if (!Math::IsFinite(OutCorners[Corner])
					|| !Math::IsFinite(OutCorners[Corner + 4])) return false;
			}
			return true;
		}

		auto BuildWorldToLight(
			const FVector3& Right, const FVector3& Up,
			const FVector3& Forward) -> FMatrix
		{
			FMatrix Result(1.0);
			SetRow(Result, 0, FVector4(Right, 0.0));
			SetRow(Result, 1, FVector4(Up, 0.0));
			SetRow(Result, 2, FVector4(Forward, 0.0));
			SetRow(Result, 3, FVector4(0.0, 0.0, 0.0, 1.0));
			return Result;
		}

		auto BuildLightProjection(
			const FVector3& Minimum, const FVector3& Maximum) -> FMatrix
		{
			const double HalfX = (Maximum.x - Minimum.x) * 0.5;
			const double HalfY = (Maximum.y - Minimum.y) * 0.5;
			const double CenterX = (Minimum.x + Maximum.x) * 0.5;
			const double CenterY = (Minimum.y + Maximum.y) * 0.5;
			const double Depth = Maximum.z - Minimum.z;
			FMatrix Result(0.0);
			SetRow(Result, 0, {1.0 / HalfX, 0.0, 0.0, -CenterX / HalfX});
			// As in the camera projection, light-view up maps to decreasing raster Y.
			SetRow(Result, 1, {0.0, -1.0 / HalfY, 0.0, CenterY / HalfY});
			SetRow(Result, 2, {0.0, 0.0, 1.0 / Depth, -Minimum.z / Depth});
			SetRow(Result, 3, {0.0, 0.0, 0.0, 1.0});
			return Result;
		}

		auto BuildClipToTexture() -> FMatrix
		{
			FMatrix Result(1.0);
			SetRow(Result, 0, {0.5, 0.0, 0.0, 0.5});
			SetRow(Result, 1, {0.0, 0.5, 0.0, 0.5});
			return Result;
		}

		auto TryFitCascade(
			const std::array<FVector3, 8>& ReceiverCorners,
			uint32 Resolution,
			const FDirectionalShadowFilter& Filter,
			const FDirectionalLightShadowBiasSettings& BiasSettings,
			const FVector3& Right,
			const FVector3& Up,
			const FVector3& Forward,
			double NearDepth,
			double FarDepth,
			double TransitionStartDepth,
			FProjectedShadowInfo& OutCascade) -> bool
		{
			FProjectedShadowInfo Candidate;
			Candidate.NearDepth = NearDepth;
			Candidate.FarDepth = FarDepth;
			Candidate.TransitionStartDepth = TransitionStartDepth;
			Candidate.Filter = Filter;
			Candidate.ReceiverCorners = ReceiverCorners;
			Candidate.CasterVolume.Right = Right;
			Candidate.CasterVolume.Up = Up;
			Candidate.CasterVolume.Forward = Forward;
			FVector3 Minimum(std::numeric_limits<double>::max());
			FVector3 Maximum(std::numeric_limits<double>::lowest());
			for (const FVector3& Corner : Candidate.ReceiverCorners)
			{
				const FVector3 LightSpace{
					Math::Dot(Right, Corner), Math::Dot(Up, Corner),
					Math::Dot(Forward, Corner)};
				Minimum = Math::Min(Minimum, LightSpace);
				Maximum = Math::Max(Maximum, LightSpace);
			}
			const double RawWidth = Maximum.x - Minimum.x;
			const double RawHeight = Maximum.y - Minimum.y;
			if (!Math::IsFinite(Minimum) || !Math::IsFinite(Maximum)
				|| RawWidth <= MatrixEpsilon || RawHeight <= MatrixEpsilon
				|| Maximum.z - Minimum.z <= MatrixEpsilon)
				return false;
			const double InnerResolution = static_cast<double>(
				Resolution - 2 * Filter.GuardTexels);
			double HalfX = RawWidth * 0.5 * Resolution
				/ InnerResolution;
			double HalfY = RawHeight * 0.5 * Resolution
				/ InnerResolution;
			Candidate.TexelWorldSize = {
				2.0 * HalfX / Resolution,
				2.0 * HalfY / Resolution};
			double CenterX = (Minimum.x + Maximum.x) * 0.5;
			double CenterY = (Minimum.y + Maximum.y) * 0.5;
			CenterX = std::round(CenterX / Candidate.TexelWorldSize.x)
				* Candidate.TexelWorldSize.x;
			CenterY = std::round(CenterY / Candidate.TexelWorldSize.y)
				* Candidate.TexelWorldSize.y;
			Minimum.x = CenterX - HalfX;
			Maximum.x = CenterX + HalfX;
			Minimum.y = CenterY - HalfY;
			Maximum.y = CenterY + HalfY;
			Minimum.z -= DirectionalShadowCasterExtrusion;
			Candidate.Bias = CalculateDirectionalShadowBias(
				Candidate.TexelWorldSize, BiasSettings);
			// Caster extrusion expands the light depth span even in close-ups.
			// The corner of the square PCF footprint is its furthest comparison.
			const double FootprintDepth = Filter.FootprintRadiusTexels
				* Math::Length(Candidate.TexelWorldSize)
				/ (Maximum.z - Minimum.z);
			Candidate.Bias.ComparisonDepth *= static_cast<float>(
				std::min(1.0, FootprintDepth / DirectionalShadowComparisonDepthBias));
			Candidate.CasterVolume.Minimum = Minimum;
			Candidate.CasterVolume.Maximum = Maximum;
			Candidate.CasterView.ViewMatrix = BuildWorldToLight(Right, Up, Forward);
			Candidate.CasterView.ProjectionMatrix = BuildLightProjection(Minimum, Maximum);
			Candidate.CasterView.ViewProjectionMatrix =
				Candidate.CasterView.ProjectionMatrix * Candidate.CasterView.ViewMatrix;
			Candidate.WorldToShadowMatrix = BuildClipToTexture()
				* Candidate.CasterView.ViewProjectionMatrix;
			if (!Math::IsFinite(Candidate.CasterView.ViewProjectionMatrix)
				|| !Math::IsFinite(Candidate.WorldToShadowMatrix)) return false;
			Candidate.CasterView.ViewRect.Width = Resolution;
			Candidate.CasterView.ViewRect.Height = Resolution;
			Candidate.CasterView.Settings.Mode.RasterMode = ERasterMode::Solid;
			Candidate.bEnabled = true;
			OutCascade = Candidate;
			return true;
		}
	}

	auto TryPrepareDirectionalShadowView(
		const FSceneView& View,
		FLightComponentId LightId,
		const FDirectionalLightSceneData& Light,
		FPreparedDirectionalShadowView& OutShadow, uint32 MaxResolution) -> bool
	{
		FPreparedDirectionalShadowView Candidate;
		using FSettings = FSceneViewDirectionalShadowSettings;
		const auto& Settings = View.Settings.DirectionalShadow;
		if (MaxResolution < FSettings::MinimumResolution) return false;
		Candidate.Resolution = std::clamp(Settings.Resolution ? Settings.Resolution : FSettings::DefaultResolution,
			FSettings::MinimumResolution, std::min(MaxResolution, FSettings::MaximumResolution));
		const double MaxDistance = !std::isfinite(Settings.MaxDistance) || Settings.MaxDistance <= 0.0
			? FSettings::DefaultMaxDistance
			: std::clamp(Settings.MaxDistance, FSettings::MinimumMaxDistance, FSettings::MaximumMaxDistance);
		FReceiverFrustum ReceiverFrustum;
		const EDirectionalShadowCandidate RequestedCandidate =
			View.Settings.DirectionalShadow.Candidate
			== EDirectionalShadowCandidate::ThreeCascades
			? EDirectionalShadowCandidate::ThreeCascades
			: EDirectionalShadowCandidate::SingleMap;
		if (!Light.bCastShadows || LightId == InvalidLightComponentId
			|| !Math::IsFinite(Light.Direction)
			|| Math::LengthSquared(Light.Direction) <= MatrixEpsilon * MatrixEpsilon)
			return false;
		std::array<FVector3, 8> LegacyCorners;
		if (RequestedCandidate == EDirectionalShadowCandidate::ThreeCascades)
		{
			if (!TryBuildReceiverFrustum(View, MaxDistance, ReceiverFrustum)) return false;
		}
		else if (!TryBuildLegacyReceiverCorners(View, MaxDistance, LegacyCorners)) return false;

		Candidate.LightId = LightId;
		Candidate.Candidate = RequestedCandidate;
		Candidate.CascadeCount = Candidate.Candidate
			== EDirectionalShadowCandidate::ThreeCascades
			? DirectionalShadowCascadeCount : 1u;
		Candidate.ViewDepthTransform = RequestedCandidate
			== EDirectionalShadowCandidate::ThreeCascades
			? ReceiverFrustum.DepthTransform : FVector4{0.0};
		const FDirectionalShadowFilter Filter = PrepareDirectionalShadowFilter(
			View.Settings.DirectionalShadow.FilterQuality);
		const FVector3 Forward = Math::Normalize(Light.Direction);
		const FVector3 PreferredUp{0.0, 0.0, 1.0};
		const FVector3 FallbackUp{0.0, 1.0, 0.0};
		const FVector3 ReferenceUp = std::abs(Math::Dot(
			Forward, PreferredUp))
			> 1.0 - ParallelAxisEpsilon ? FallbackUp : PreferredUp;
		const FVector3 Right = Math::Normalize(Math::Cross(ReferenceUp, Forward));
		const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
		if (!Math::IsFinite(Right) || !Math::IsFinite(Up))
			return false;
		Candidate.LightDirection = Light.Direction;
		Candidate.DiagnosticMode = static_cast<size_t>(
			View.Settings.DirectionalShadow.DiagnosticMode)
			< static_cast<size_t>(EDirectionalShadowDiagnosticMode::Count)
			? View.Settings.DirectionalShadow.DiagnosticMode
			: EDirectionalShadowDiagnosticMode::Lit;
		Candidate.SplitDepths[0] = RequestedCandidate
			== EDirectionalShadowCandidate::ThreeCascades
			? ReceiverFrustum.NearDepth : 0.0;
		Candidate.SplitDepths[Candidate.CascadeCount] = RequestedCandidate
			== EDirectionalShadowCandidate::ThreeCascades
			? ReceiverFrustum.FarDepth : MaxDistance;
		for (uint32 Boundary = 1; Boundary < Candidate.CascadeCount; ++Boundary)
		{
			const double P = static_cast<double>(Boundary)
				/ static_cast<double>(Candidate.CascadeCount);
			const double Uniform = ReceiverFrustum.NearDepth
				+ (ReceiverFrustum.FarDepth - ReceiverFrustum.NearDepth) * P;
			const double Logarithmic = ReceiverFrustum.bPerspective
				? ReceiverFrustum.NearDepth * std::pow(
					ReceiverFrustum.FarDepth / ReceiverFrustum.NearDepth, P)
				: Uniform;
			Candidate.SplitDepths[Boundary] = ReceiverFrustum.bPerspective
				? DirectionalShadowSplitLambda * Logarithmic
					+ (1.0 - DirectionalShadowSplitLambda) * Uniform
				: Uniform;
		}
		for (uint32 CascadeIndex = 0;
			CascadeIndex < Candidate.CascadeCount; ++CascadeIndex)
		{
			const double NearDepth = Candidate.SplitDepths[CascadeIndex];
			const double FarDepth = Candidate.SplitDepths[CascadeIndex + 1];
			if (!std::isfinite(NearDepth) || !std::isfinite(FarDepth)
				|| FarDepth <= NearDepth + MatrixEpsilon) return false;
			const double TransitionStart = CascadeIndex == 0 ? NearDepth
				: NearDepth - DirectionalShadowTransitionFraction
					* (FarDepth - NearDepth);
			std::array<FVector3, 8> SliceCorners{};
			if (RequestedCandidate == EDirectionalShadowCandidate::ThreeCascades)
			{
				if (!BuildReceiverSlice(
						ReceiverFrustum, TransitionStart, FarDepth, SliceCorners)) return false;
			}
			else
			{
				SliceCorners = LegacyCorners;
			}
			if (!TryFitCascade(SliceCorners, Candidate.Resolution, Filter, Light.ShadowBias, Right, Up, Forward,
					NearDepth, FarDepth, TransitionStart,
					Candidate.Cascades[CascadeIndex])) return false;
			Candidate.Cascades[CascadeIndex].CasterView.MaterialTimeSeconds = View.MaterialTimeSeconds;
			Candidate.Cascades[CascadeIndex].CasterView.FeatureLevel = View.GetFeatureLevel();
		}
		Candidate.bEnabled = true;
		for (uint32 Index = 0; Index < Candidate.CascadeCount; ++Index)
			Candidate.Cascades[Index].CasterView.ViewLocation = View.ViewLocation;

		OutShadow = Candidate;
		return true;
	}

	namespace
	{
		enum class EDirectionalShadowBoundsClassification : uint8
		{
			InsideOrIntersecting,
			Outside,
			InvalidBoundsFallback,
		};

		struct FCasterProjectionBasis
		{
			FVector3 Right;
			FVector3 Up;
			FVector3 Forward;
			FVector3 AbsoluteRight;
			FVector3 AbsoluteUp;
			FVector3 AbsoluteForward;
			double MaximumAxisSum;
		};

		struct FProjectedCasterBox
		{
			FVector3 Minimum;
			FVector3 Maximum;
			double ContactEpsilon;
			double Roundoff;
		};

		auto MakeCasterProjectionBasis(const FDirectionalShadowVolume& Volume) -> FCasterProjectionBasis
		{
			const auto Right = Math::Abs(Volume.Right);
			const auto Up = Math::Abs(Volume.Up);
			const auto Forward = Math::Abs(Volume.Forward);
			return {Volume.Right, Volume.Up, Volume.Forward, Right, Up, Forward,
				std::max({Right.x + Right.y + Right.z, Up.x + Up.y + Up.z,
					Forward.x + Forward.y + Forward.z})};
		}

		auto ShadowBoundsContactEpsilon(const FVector3& Minimum, const FVector3& Maximum) -> double
		{
			const auto Min = Math::Abs(Minimum);
			const auto Max = Math::Abs(Maximum);
			return BoundsContactEpsilon * std::max({1.0, Min.x, Min.y, Min.z, Max.x, Max.y, Max.z});
		}

		auto ProjectCasterBox(const FCasterProjectionBasis& Basis, const FBoxSphereBounds& Box)
			-> std::optional<FProjectedCasterBox>
		{
			const FVector3 Center{Math::Dot(Basis.Right, Box.Origin), Math::Dot(Basis.Up, Box.Origin),
				Math::Dot(Basis.Forward, Box.Origin)};
			const FVector3 Extent{Math::Dot(Basis.AbsoluteRight, Box.BoxExtent),
				Math::Dot(Basis.AbsoluteUp, Box.BoxExtent), Math::Dot(Basis.AbsoluteForward, Box.BoxExtent)};
			const FVector3 Minimum = Center - Extent;
			const FVector3 Maximum = Center + Extent;
			if (!Math::IsFinite(Minimum) || !Math::IsFinite(Maximum)) return {};
			const FVector3 Magnitude = Math::Abs(Box.Origin) + Box.BoxExtent;
			const double ArithmeticScale = std::max({1.0, Magnitude.x, Magnitude.y, Magnitude.z})
				* Basis.MaximumAxisSum;
			return FProjectedCasterBox{Minimum, Maximum, ShadowBoundsContactEpsilon(Minimum, Maximum),
				32.0 * std::numeric_limits<double>::epsilon() * ArithmeticScale};
		}

		auto ClassifyCasterBoxRange(const FDirectionalShadowVolume& Volume,
			const FVector3& Minimum, const FVector3& Maximum, double Epsilon)
			-> EDirectionalShadowBoundsClassification
		{
			const bool bOutside = Maximum.x < Volume.Minimum.x - Epsilon
				|| Minimum.x > Volume.Maximum.x + Epsilon
				|| Maximum.y < Volume.Minimum.y - Epsilon
				|| Minimum.y > Volume.Maximum.y + Epsilon
				|| Maximum.z < Volume.Minimum.z - Epsilon
				|| Minimum.z > Volume.Maximum.z + Epsilon;
			return bOutside ? EDirectionalShadowBoundsClassification::Outside
				: EDirectionalShadowBoundsClassification::InsideOrIntersecting;
		}

		auto ClassifyProjectedCasterBox(const FDirectionalShadowVolume& Volume,
			const std::optional<FProjectedCasterBox>& Projected, const FBox& WorldBounds)
			-> EDirectionalShadowBoundsClassification
		{
			if (!Projected) return EDirectionalShadowBoundsClassification::InvalidBoundsFallback;
			bool bNearBoundary = false;
			for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				const double Lower = Volume.Minimum[Axis] - Projected->ContactEpsilon;
				const double Upper = Volume.Maximum[Axis] + Projected->ContactEpsilon;
				bNearBoundary |= std::abs(Projected->Maximum[Axis] - Lower) <= Projected->Roundoff
					|| std::abs(Projected->Minimum[Axis] - Upper) <= Projected->Roundoff;
			}
			if (!bNearBoundary)
				return ClassifyCasterBoxRange(Volume, Projected->Minimum, Projected->Maximum, Projected->ContactEpsilon);

			// Center/extent changes rounding order. Preserve the old decision at the
			// contact tolerance threshold; ordinary interior/exterior boxes avoid this path.
			FVector3 Minimum(std::numeric_limits<double>::max());
			FVector3 Maximum(std::numeric_limits<double>::lowest());
			for (uint32 Corner = 0; Corner < 8; ++Corner)
			{
				const FVector3 World{(Corner & 1u) != 0 ? WorldBounds.Max.x : WorldBounds.Min.x,
					(Corner & 2u) != 0 ? WorldBounds.Max.y : WorldBounds.Min.y,
					(Corner & 4u) != 0 ? WorldBounds.Max.z : WorldBounds.Min.z};
				const FVector3 LightSpace{Math::Dot(Volume.Right, World), Math::Dot(Volume.Up, World),
					Math::Dot(Volume.Forward, World)};
				Minimum = Math::Min(Minimum, LightSpace);
				Maximum = Math::Max(Maximum, LightSpace);
			}
			return ClassifyCasterBoxRange(Volume, Minimum, Maximum, ShadowBoundsContactEpsilon(Minimum, Maximum));
		}
	}

	auto MakeDirectionalShadowSamplerDesc() -> FRHISamplerDesc
	{
		FRHISamplerDesc Result = FRHISamplerDesc::LinearClamp();
		Result.AddressU = ESamplerAddressMode::ClampToBorder;
		Result.AddressV = ESamplerAddressMode::ClampToBorder;
		Result.AddressW = ESamplerAddressMode::ClampToBorder;
		Result.bEnableCompare = true;
		Result.CompareOp = ESamplerCompareOp::LessOrEqual;
		Result.MinLod = 0.0f;
		Result.MaxLod = 0.0f;
		Result.BorderColor = ESamplerBorderColor::FloatOpaqueWhite;
		return Result;
	}

	auto GatherShadowPrimitives(std::span<const FPrimitiveSceneInfo* const> Primitives,
		std::span<const FPrimitiveBounds> Bounds, std::span<const FPrimitiveFlagsCompact> Flags, FViewInfo& View,
		const Tasks::FTask& Publication, bool bDisableCulling) -> Tasks::TTask<bool>
	{
		const auto& Lights = View.Logical.PreparedView->DirectionalShadows;
		if (Lights.empty()) return {};
		auto Gather = [Primitives, Bounds, Flags, &View, &Lights, bDisableCulling] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GatherShadowPrimitives");
			const auto Start = FTime::Nanoseconds();
			check(Primitives.size() == Bounds.size() && Bounds.size() == Flags.size());
			const size_t Count = (Primitives.size() + ShadowPrimitivesPerPacket - 1) / ShadowPrimitivesPerPacket;
			struct FProjection
			{
				const FProjectedShadowInfo& Shadow;
				FBoxScreenSizeProjection ScreenSize;
				std::vector<FShadowCasterPacket>& Packets;
				uint32 Cascade;
				size_t Basis;
			};
			std::vector<FProjection> Projections;
			std::vector<FCasterProjectionBasis> Bases;
			auto& Resolved = View.Resolved.Scene.DirectionalShadows;
			Resolved.resize(Lights.size());
			Projections.reserve(Lights.size() * DirectionalShadowCascadeCount);
			for (size_t I = 0; I < Lights.size(); ++I)
			{
				const auto Fit = Lights[I].View.GetProjections();
				auto& Cascades = Resolved[I].Cascades;
				Cascades.resize(Fit.size());
				for (uint32 C = 0; C < Fit.size(); ++C)
				{
					const auto& Shadow = Fit[C];
					if (!Shadow.bEnabled) continue;
					const auto& Volume = Shadow.CasterVolume;
					size_t Basis = 0;
					for (; Basis < Bases.size(); ++Basis)
						if (Bases[Basis].Right == Volume.Right && Bases[Basis].Up == Volume.Up
							&& Bases[Basis].Forward == Volume.Forward) break;
					if (Basis == Bases.size()) Bases.push_back(MakeCasterProjectionBasis(Volume));
					auto& Packets = Cascades[C].Casters;
					Packets.resize(Count);
					Projections.push_back({Shadow, FBoxScreenSizeProjection(Shadow.CasterView), Packets, C, Basis});
				}
			}

			struct FRangeCounts
			{
				size_t Submitted = 0, Hidden = 0, Static = 0, Spline = 0;
				bool bSucceeded = false;
			};
			std::vector<FRangeCounts> Ranges(Count);
			const auto CachedPasses = RendererPrivate::FPassProcessorManager::GetCachedPassMask(EShadingPath::Deferred);
			auto GatherRange = [&](uint64 Range) {
				auto& Counts = Ranges[Range];
				const size_t Begin = Range * ShadowPrimitivesPerPacket;
				const size_t End = std::min(Begin + ShadowPrimitivesPerPacket, Primitives.size());
				try
				{
					for (size_t Index = Begin; Index < End; ++Index)
					{
						if (!Flags[Index].bCastShadow) continue;
						++Counts.Submitted;
						if (!Flags[Index].bVisible) { ++Counts.Hidden; continue; }
						const auto& Info = *Primitives[Index];
						Counts.Static += Info.GetKind() == EPrimitiveSceneProxyKind::StaticMesh;
						Counts.Spline += Info.GetKind() == EPrimitiveSceneProxyKind::SplineMesh;
						const auto& Box = Bounds[Index].BoxSphereBounds;
						std::optional<FProjectedCasterBox> Projected;
						size_t LastBasis = Bases.size();
						for (const auto& P : Projections)
						{
							auto& Packet = P.Packets[Range];
							if (!bDisableCulling)
							{
								if (LastBasis != P.Basis)
								{
									LastBasis = P.Basis;
									if (Box.IsValid()) Projected = ProjectCasterBox(Bases[P.Basis], Box);
								}
								const auto Classification = ClassifyProjectedCasterBox(P.Shadow.CasterVolume, Projected, Info.GetWorldBounds());
								if (Classification == EDirectionalShadowBoundsClassification::Outside) continue;
								Packet.InvalidBoundsFallbacks += Classification == EDirectionalShadowBoundsClassification::InvalidBoundsFallback;
							}
							Packet.AddPrimitive(Info, P.Shadow.CasterView, P.ScreenSize.Project(Info.GetWorldBounds()),
								CachedPasses, View.Logical.bAllowInstanceRanges);
						}
					}
					Counts.bSucceeded = true;
				}
				catch (...) { /* Reject the entire view before consuming partial command lists. */ }
			};
			if (Count > 1 && IsTaskSchedulerRunning())
				Tasks::ParallelFor("Renderer.GatherShadowPrimitives", Count, GatherRange);
			else for (size_t Range = 0; Range < Count; ++Range) GatherRange(Range);

			auto& Stats = View.Observation.Telemetry.View.DirectionalShadow;
			++Stats.ShadowSceneTraversals;
			for (const auto& Range : Ranges)
			{
				if (!Range.bSucceeded) return false;
				Stats.ShadowUniqueSubmittedCasters += Range.Submitted;
				Stats.ShadowUniqueHiddenCasters += Range.Hidden;
				Stats.ShadowUniqueEligibleStaticMeshCasters += Range.Static;
				Stats.ShadowUniqueEligibleSplineMeshCasters += Range.Spline;
			}
			const auto Submitted = Stats.ShadowUniqueSubmittedCasters;
			const auto Hidden = Stats.ShadowUniqueHiddenCasters;
			Stats.ShadowCascadeClassificationTests += (Submitted - Hidden) * Projections.size();
			for (const auto& P : Projections)
			{
				size_t Members = 0, Invalid = 0;
				for (const auto& Packet : P.Packets)
				{
					Members += Packet.Members;
					Invalid += Packet.InvalidBoundsFallbacks;
				}
				const size_t Culled = Submitted - Hidden - Members;
				auto& Cascade = Stats.ShadowCascades[P.Cascade];
				Cascade.SubmittedCasters += Submitted;
				Cascade.HiddenCasters += Hidden;
				Cascade.CulledCasters += Culled;
				Cascade.InvalidBoundsFallbacks += Invalid;
				Stats.ShadowSubmittedCasters += Submitted;
				Stats.ShadowHiddenCasters += Hidden;
				Stats.ShadowCulledCasters += Culled;
				Stats.ShadowInvalidBoundsFallbacks += Invalid;
				Stats.ShadowMembershipPopcount += Members;
			}
			const auto Duration = FTime::Nanoseconds() - Start;
			Stats.ShadowGatherNanoseconds += Duration;
			Stats.ShadowLogicalPreparationNanoseconds += Duration;
			return true;
		};
		if (!Publication.IsCompleted())
			return Tasks::Launch("Renderer.GatherShadowPrimitives", std::move(Gather), Tasks::Prerequisites(Publication));
		if (Primitives.size() > ShadowPrimitivesPerPacket && IsTaskSchedulerRunning())
			return Tasks::Launch("Renderer.GatherShadowPrimitives", std::move(Gather));
		return Tasks::MakeCompletedTask(Gather());
	}
}
