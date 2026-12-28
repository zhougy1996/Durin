#include "LightSceneInfo.h"
#include "Materials/MaterialInterface.h"
#include <gtest/gtest.h>

#include "GBufferContract.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "Renderers/DisplayMapping.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ShadowMapLayout.h"
#include "Renderers/ViewPreparationMath.h"
#include "SceneViewProjection.h"
#include "StaticMesh/StaticMeshResources.h"

namespace Durin
{
	TEST(FRendererSceneViewTests, TranslatedLightsPreserveFractionalOffsetsAtLargeOrigins)
	{
		const FVector3 Offset{12.125, -3.25, 0.0625};
		FViewInfo View;
		View.ViewLocation = FVector3{1099511627776.0, -1099511627776.0, 1099511627776.0};
		View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
		View.ViewProjectionMatrix = View.ViewMatrix;
		FSortedLightSetSceneInfo Lights;
		const FLightSceneInfo Point(std::make_shared<FPointLightSceneProxy>(FLightComponentId(1),
			FPointLightSceneData{.Position = View.ViewLocation + Offset, .Range = 4.0f}), 0);
		Lights.SortedLights.emplace_back(&Point);
		Lights.SortLights();
		View.VisibleLightInfos.resize(1, {true});
		View.UpdateLocalLightCounts(Lights);
		const auto Grid = BuildLocalLightGrid(View, Lights, UINT32_MAX);
		FForwardLocalLightUniform Record;
		ASSERT_GE(Grid.Upload.size(), 80u + sizeof(Record));
		std::memcpy(&Record, Grid.Upload.data() + 80, sizeof(Record));
		EXPECT_EQ(FVector3f(Record.PositionInverseRange), FVector3f(Offset));
		EXPECT_EQ(BuildViewLightingUniform({}, View).ViewPosition, FVector4f(0.0f));
	}

	TEST(FRendererSceneViewTests, ShadowReceiverMatricesAndDepthUseTheSameTranslatedOrigin)
	{
		FSceneView View;
		View.ViewLocation = FVector3{1099511627776.0, -1099511627776.0, 1099511627776.0};

		const FDirectionalLightSceneProxy Light(FLightComponentId{}, {});
		FDirectionalShadow Shadow;
		Shadow.Light = &Light;
		Shadow.Cascades.resize(1);
		Shadow.ViewDepthTransform = FVector4{1, 0, 0, -View.ViewLocation.x};
		Shadow.Cascades[0].WorldToShadowMatrix = Math::TranslationMatrix(-View.ViewLocation);
		Shadow.Target.Layout = FDirectionalShadowMapLayout::MakeAtlas(Shadow.Resolution, Shadow.NumCascades(), 8192);
		const auto Uniform = BuildViewLightingUniform(View, Shadow);
		EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Control.z, 0.0f);
		EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Control.w, 0.0f);
		const FVector4f Relative{12.125f, -3.25f, 0.0625f, 1.0f};
		EXPECT_EQ(glm::transpose(Uniform.DirectionalShadow.Cascades[0].WorldToShadow) * Relative, Relative);
		EXPECT_FLOAT_EQ(Math::Dot(Uniform.DirectionalShadow.ViewDepthTransform, Relative), 12.125f);
	}

	TEST(FRendererSceneViewTests, ShadowDepthAndReceiversShareProjectionPlacement)
	{
		const FSceneView View;
		const FDirectionalLightSceneProxy Light(FLightComponentId{}, {});
		FDirectionalShadow Shadow;
		Shadow.Light = &Light;
		Shadow.Cascades.resize(3);
		Shadow.Resolution = 512;
		Shadow.Cascades[0].Filter.GuardTexels = 2;
		auto& Layout = Shadow.Target.Layout;
		Layout = FDirectionalShadowMapLayout::MakeAtlas(512, 3, 1024);
		std::swap(Layout.Regions[0], Layout.Regions[1]);
		ASSERT_TRUE(Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
		const auto Uniform = BuildViewLightingUniform(View, Shadow);
		ASSERT_EQ(Uniform.DirectionalShadow.Control.x, 1.0f);
		for (uint32 Index = 0; Index < Shadow.NumCascades(); ++Index)
		{
			const auto& Tile = Layout.Regions[Index];
			const auto& Packed = Uniform.DirectionalShadow.Cascades[Index];
			EXPECT_EQ(FVector3f(Packed.MapInfo), FVector3f(Tile.X, Tile.Y, Tile.Width));
			EXPECT_EQ(glm::transpose(Packed.WorldToShadow) * FVector4f(0, 0, 0, 1),
				FVector4f(Tile.X / 1024.0f, Tile.Y / 1024.0f, 0, 1));
		}
		const auto& First = Uniform.DirectionalShadow.Cascades[0];
		EXPECT_FLOAT_EQ(First.Filter.x, 1.0f / 1024);
		EXPECT_FLOAT_EQ(First.Filter.y, 1.0f / 1024);
		EXPECT_FLOAT_EQ(First.ValidRegion.x, 514.0f / 1024);
		EXPECT_FLOAT_EQ(First.ValidRegion.w, 510.0f / 1024);
		Layout.Regions[0].X++;
		EXPECT_EQ(BuildViewLightingUniform(View, Shadow).DirectionalShadow.Control.x, 0.0f);
		Layout.Regions[0].X--;
		EXPECT_TRUE(Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
		--Layout.Regions[0].X;
		EXPECT_FALSE(Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
	}

	TEST(FRendererSceneViewTests, ShadowAtlasWrapsWithoutOverlapping)
	{
		FDirectionalShadow Shadow;
		Shadow.Cascades.resize(3);
		Shadow.Resolution = 512;
		auto Layout = FDirectionalShadowMapLayout::MakeAtlas(512, 3, 1024);
		EXPECT_EQ(Layout.Width, 1024u);
		EXPECT_EQ(Layout.Height, 1024u);
		EXPECT_EQ(Layout.Regions[2], (FSceneViewRect{0, 512, 512, 512}));
		EXPECT_FALSE(FDirectionalShadowMapLayout::MakeAtlas(512, 3, 1023).IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
		ASSERT_TRUE(Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
		--Layout.Regions[2].Y;
		EXPECT_FALSE(Layout.IsValidFor(Shadow.Resolution, Shadow.NumCascades()));
	}

	TEST(FRendererSceneViewTests, TranslatedHistoryProjectionIncludesOriginMotionBeforeNarrowing)
	{
		const FVector3 PreviousOrigin{1099511627776.0, 1099511627776.0, 1099511627776.0};
		FSceneView Current;
		Current.ViewLocation = PreviousOrigin + FVector3{0.125, -0.25, 0.0625};
		Current.ViewMatrix = Math::TranslationMatrix(-Current.ViewLocation);
		const FMatrix PreviousClip = Math::TranslationMatrix(-PreviousOrigin);
		const FMatrix4f CurrentRelativeToPreviousClip(PreviousClip * Math::TranslationMatrix(Current.ViewLocation));
		const FVector4f Position{4.0f, 2.0f, -1.0f, 1.0f};
		EXPECT_EQ(CurrentRelativeToPreviousClip * Position, (FVector4f{4.125f, 1.75f, -0.9375f, 1.0f}));
		FMatrix Inverse;
		ASSERT_TRUE(Math::TryInverse(Current.GetTranslatedWorldToClip(), Inverse));
		EXPECT_EQ(FMatrix4f(Inverse) * Position, Position);
	}

	TEST(FRendererSceneViewTests, CloudTexturePhasesPreserveAbsolutePatternsAtLargeOrigins)
	{
		using FCloud = FVolumetricCloudSpatialRenderer;
		FCloud::FParameters Parameters;
		Parameters.BaseFrequency = FVector3f(0.125f);
		Parameters.DetailFrequency = FVector3f(0.25f);
		Parameters.WeatherFrequency = FVector2f(0.5f);
		Parameters.WindOffset = FVector3f(0.125f);
		Parameters.WeatherOffset = FVector2f(0.25f);
		const FVector3 Origin{1099511627776.5, -1099511627776.25, 1099511627776.125};
		const auto Phases = FCloud::CalculateTexturePhases(Parameters, Origin);
		EXPECT_EQ(Phases.Base, (FVector3f{0.1875f, 0.09375f, 0.140625f}));
		EXPECT_EQ(Phases.Weather, (FVector2f{0.5f, 0.125f}));
		// Evaluate a nearby sample in translated space and compare to a double absolute oracle.
		const FVector3 Offset{0.25, 0.5, -0.75};
		for (uint32 Axis = 0; Axis < 3; ++Axis)
		{
			const double Absolute = (Origin[Axis] + Offset[Axis]) * Parameters.BaseFrequency[Axis]
				+ Parameters.WindOffset[Axis];
			const float Relative = static_cast<float>(Offset[Axis]) * Parameters.BaseFrequency[Axis] + Phases.Base[Axis];
			EXPECT_NEAR(Relative - std::floor(Relative), Absolute - std::floor(Absolute), 1.0e-5);
			const double Detail = Origin[Axis] * Parameters.DetailFrequency[Axis]
				+ static_cast<double>(Parameters.WindOffset[Axis]) * 3.7f;
			EXPECT_FLOAT_EQ(Phases.Detail[Axis], static_cast<float>(Detail - std::floor(Detail)));
		}
	}

	TEST(FDisplayMappingTests, ACESGoldensAreFiniteMonotonicAndClamped)
	{
		const std::array<float, 5> Inputs{0.0f, 0.18f, 1.0f, 4.0f, 64.0f};
		const std::array<float, 5> Expected{
			0.0f, 0.26689893f, 0.80379748f, 0.97341710f, 1.0f};
		float Previous = -1.0f;
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
		{
			const FVector3f Mapped =
				DisplayMapping::MapSceneLinearToDisplayLinear(
					FVector3f(Inputs[Index]), 0.0f);
			EXPECT_NEAR(Mapped.x, Expected[Index], 1.0e-6f);
			EXPECT_EQ(Mapped.x, Mapped.y);
			EXPECT_EQ(Mapped.y, Mapped.z);
			EXPECT_TRUE(std::isfinite(Mapped.x));
			EXPECT_GE(Mapped.x, Previous);
			EXPECT_GE(Mapped.x, 0.0f);
			EXPECT_LE(Mapped.x, 1.0f);
			Previous = Mapped.x;
		}
	}

	TEST(FDisplayMappingTests, ExposureAndInvalidValuesUseFrozenFallbacks)
	{
		EXPECT_FLOAT_EQ(
			DisplayMapping::CanonicalizeExposureEV(
				std::numeric_limits<float>::quiet_NaN()),
			DisplayMapping::DefaultExposureEV);
		EXPECT_FLOAT_EQ(
			DisplayMapping::CanonicalizeExposureEV(100.0f),
			DisplayMapping::MaximumExposureEV);
		EXPECT_FLOAT_EQ(
			DisplayMapping::CanonicalizeExposureEV(-100.0f),
			DisplayMapping::MinimumExposureEV);
		EXPECT_FLOAT_EQ(DisplayMapping::CalculateExposureScale(1.0f), 2.0f);
		const FVector3f PlusOne =
			DisplayMapping::MapSceneLinearToDisplayLinear(
				FVector3f(0.18f), 1.0f);
		EXPECT_NEAR(PlusOne.x, 0.50364438f, 1.0e-6f);
		const FVector3f Invalid =
			DisplayMapping::MapSceneLinearToDisplayLinear(
				{std::numeric_limits<float>::infinity(),
				 std::numeric_limits<float>::quiet_NaN(), -1.0f},
				std::numeric_limits<float>::quiet_NaN());
		EXPECT_EQ(Invalid, FVector3f(0.0f));
		EXPECT_FLOAT_EQ(DisplayMapping::MapOutputAlpha(0.4f), 0.4f);
		EXPECT_FLOAT_EQ(DisplayMapping::MapOutputAlpha(2.0f), 1.0f);
		EXPECT_FLOAT_EQ(
			DisplayMapping::MapOutputAlpha(
				std::numeric_limits<float>::quiet_NaN()),
			0.0f);
	}

	TEST(FDisplayMappingTests, SceneViewExposureDefaultsAndCopiesPerView)
	{
		FSceneView First;
		FSceneView Second;
		EXPECT_FLOAT_EQ(First.Settings.PostProcess.ExposureEV, 0.0f);
		First.Settings.PostProcess.ExposureEV = 2.0f;
		EXPECT_FLOAT_EQ(First.Settings.PostProcess.ExposureEV, 2.0f);
		EXPECT_FLOAT_EQ(Second.Settings.PostProcess.ExposureEV, 0.0f);
	}

	namespace
	{
		auto MakePerspectiveProjection(
			double VerticalFieldOfViewDegrees,
			double AspectRatio,
			double NearClip,
			double FarClip) -> FMatrix
		{
			const double YScale = 1.0 / std::tan(
				Math::DegreesToRadians(VerticalFieldOfViewDegrees) * 0.5);
			FMatrix Projection(0.0);
			Projection[1][0] = YScale / AspectRatio;
			Projection[2][1] = -YScale;
			Projection[0][2] = -NearClip / (FarClip - NearClip);
			Projection[3][2] =
				NearClip * FarClip / (FarClip - NearClip);
			Projection[0][3] = 1.0;
			return Projection;
		}

		auto MakeOrthographicProjection(
			double HalfWidth,
			double HalfHeight,
			double NearClip,
			double FarClip) -> FMatrix
		{
			FMatrix Projection(0.0);
			Projection[1][0] = 1.0 / HalfWidth;
			Projection[2][1] = -1.0 / HalfHeight;
			Projection[0][2] = -1.0 / (FarClip - NearClip);
			Projection[3][2] = FarClip / (FarClip - NearClip);
			Projection[3][3] = 1.0;
			return Projection;
		}

		auto ExpectDepthMapping(
			const FMatrix& Projection,
			double NearClip,
			double FarClip) -> void
		{
			const FVector4 NearPoint =
				Projection * FVector4(NearClip, 0.0, 0.0, 1.0);
			const FVector4 FarPoint =
				Projection * FVector4(FarClip, 0.0, 0.0, 1.0);
			EXPECT_NEAR(NearPoint.z / NearPoint.w, 1.0, 1.0e-12);
			EXPECT_NEAR(FarPoint.z / FarPoint.w, 0.0, 1.0e-12);
		}
	} // namespace

	TEST(FRendererSceneViewTests,
		GBufferStage0OctahedralUNorm8NormalsMeetAngularTolerance)
	{
		double MaximumErrorDegrees = 0.0;
		for (int Latitude = -90; Latitude <= 90; ++Latitude)
		{
			const double LatitudeRadians =
				Math::DegreesToRadians(static_cast<double>(Latitude));
			for (int Longitude = 0; Longitude < 360; ++Longitude)
			{
				const double LongitudeRadians =
					Math::DegreesToRadians(static_cast<double>(Longitude));
				const FVector3f Normal{
					static_cast<float>(std::cos(LatitudeRadians)
						* std::cos(LongitudeRadians)),
					static_cast<float>(std::cos(LatitudeRadians)
						* std::sin(LongitudeRadians)),
					static_cast<float>(std::sin(LatitudeRadians))};
				FVector2f Encoded =
					GBufferContract::EncodeOctahedralNormal(Normal);
				Encoded.x = std::round(std::clamp(Encoded.x, 0.0f, 1.0f)
					* 255.0f) / 255.0f;
				Encoded.y = std::round(std::clamp(Encoded.y, 0.0f, 1.0f)
					* 255.0f) / 255.0f;
				const FVector3f Decoded =
					GBufferContract::DecodeOctahedralNormal(Encoded);
				const double ErrorDegrees = Math::RadiansToDegrees(std::acos(
					std::clamp(static_cast<double>(Math::Dot(Normal, Decoded)),
						-1.0, 1.0)));
				MaximumErrorDegrees = std::max(
					MaximumErrorDegrees, ErrorDegrees);
			}
		}
		EXPECT_LE(MaximumErrorDegrees, 1.0);
	}

	TEST(FRendererSceneViewTests,
		GBufferStage0DepthReconstructionMeetsViewRelativeTolerance)
	{
		auto GetDevicePosition = [](const FMatrix& Projection,
			const FVector3f& Point) {
			const FMatrix4f ShaderProjection(Projection);
			const FVector4f Clip =
				ShaderProjection * FVector4f(Point, 1.0f);
			EXPECT_GT(std::abs(Clip.w), 1.0e-8f);
			return FVector3f(Clip) / Clip.w;
		};
		auto ExpectError = [](const FVector3f& Point,
			const FVector3f& Reconstructed) {
				const double Error = Math::Length(
					FVector3(Reconstructed) - FVector3(Point));
				const double Distance = Math::Length(FVector3(Point));
				EXPECT_LE(Error,
					GBufferContract::GetPositionTolerance(Distance));
		};

		constexpr float NearClip = 0.1f;
		constexpr float FarClip = 500000.0f;
		constexpr float AspectRatio = 16.0f / 9.0f;
		constexpr float FieldOfViewDegrees = 60.0f;
		FMatrix Perspective;
		ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
			FieldOfViewDegrees, AspectRatio, NearClip, FarClip,
			Perspective));
		const std::array PerspectivePoints{
			FVector3f{0.1f, 0.0f, 0.0f},
			FVector3f{1.0f, 0.25f, -0.1f},
			FVector3f{1000.0f, 700.0f, 300.0f},
			FVector3f{200000.0f, -150000.0f, 80000.0f}};
		for (const FVector3f& Point : PerspectivePoints)
		{
			const FVector3f Device = GetDevicePosition(Perspective, Point);
			FVector3 Reconstructed;
			ASSERT_TRUE(GBufferContract::ReconstructViewPositionAnalytic(
				Perspective, FVector2f(Device), Device.z, Reconstructed));
			ExpectError(Point, FVector3f(Reconstructed));
		}

		constexpr float HalfWidth = 200000.0f;
		constexpr float HalfHeight = 100000.0f;
		FMatrix Orthographic = MakeOrthographicProjection(
			HalfWidth, HalfHeight, NearClip, FarClip);
		const std::array OrthographicPoints{
			FVector3f{0.1f, 0.0f, 0.0f},
			FVector3f{1000.0f, 700.0f, 300.0f},
			FVector3f{200000.0f, -150000.0f, 80000.0f}};
		for (const FVector3f& Point : OrthographicPoints)
		{
			const FVector3f Device = GetDevicePosition(Orthographic, Point);
			FVector3 Reconstructed;
			ASSERT_TRUE(GBufferContract::ReconstructViewPositionAnalytic(
				Orthographic, FVector2f(Device), Device.z, Reconstructed));
			ExpectError(Point, FVector3f(Reconstructed));
		}
	}

	TEST(FRendererSceneViewTests,
		GBufferDecodePublishesGeometryChannels)
	{
		const GBufferContract::FDecodedRecord Record =
			GBufferContract::DecodeRecord(
				{0.25f, 0.5f, 0.75f, 0.8f},
				{0.5f, 0.5f, 0.5f, 0.5f},
				{0.125f, 0.5f, 0.4f, 1.0f / 255.0f});
		EXPECT_EQ(Record.BaseColor, FVector3f(0.25f, 0.5f, 0.75f));
		EXPECT_FLOAT_EQ(Record.Metallic, 0.125f);
		EXPECT_FLOAT_EQ(Record.Specular, .5f);
		const auto Authored = GBufferContract::DecodeRecord({}, {.5f,.5f,.5f,.5f}, {0.f, .75f, .4f, 129.f/255.f});
		EXPECT_FLOAT_EQ(Authored.Specular, .75f);
		EXPECT_TRUE(Authored.IsStandardLit());
		const auto ExactDefault = GBufferContract::DecodeRecord({}, {.5f,.5f,.5f,.5f}, {0.f, 128.f/255.f, .4f, 1.f/255.f});
		EXPECT_FLOAT_EQ(ExactDefault.Specular, .5f);
		EXPECT_FLOAT_EQ(Record.Roughness, 0.4f);
		EXPECT_FLOAT_EQ(Record.AmbientOcclusion, 0.8f);
		EXPECT_FLOAT_EQ(Record.EffectiveOpacity, 1.0f);
		EXPECT_EQ(Record.Flags, GBufferContract::StandardLitFlag);
		EXPECT_TRUE(Record.IsStandardLit());
		EXPECT_EQ(Record.ShadingNormal, FVector3f(0.0f, 0.0f, 1.0f));
		EXPECT_EQ(Record.GeometricNormal, FVector3f(0.0f, 0.0f, 1.0f));

		FVector3 Reconstructed;
		EXPECT_FALSE(GBufferContract::ReconstructViewPositionAnalytic(
			FMatrix(0.0), FVector2f(0.0f), 0.5, Reconstructed));
	}


	TEST(FRendererSceneViewTests, ClearCoatModelDataDecodesWithoutChangingNormalsOrDefaultLit)
	{
		for (uint32 Weight : {0u, 128u, 255u})
			for (uint32 Rough : {11u, 26u, 102u, 255u})
			{
				const FVector4f Normals{.2f, .7f, .6f, .4f};
				const FVector4f Model{Weight / 255.f, Rough / 255.f, 0, 0};
				const auto Coat = GBufferContract::DecodeRecord({.2f, .4f, .6f, .8f}, Normals, {.3f, .75f, .6f, 130.f / 255.f}, Model);
				const auto Base = GBufferContract::DecodeRecord({.2f, .4f, .6f, .8f}, Normals, {.3f, .75f, .6f, 129.f / 255.f}, Model);
				EXPECT_TRUE(Coat.IsClearCoat());
				EXPECT_FALSE(Coat.IsStandardLit());
				EXPECT_FLOAT_EQ(Coat.ClearCoat, Model.x);
				EXPECT_FLOAT_EQ(Coat.ClearCoatRoughness, std::clamp(Model.y, .045f, 1.f));
				EXPECT_FLOAT_EQ(Coat.Specular, .75f);
				EXPECT_FLOAT_EQ(Base.ClearCoat, 0.f);
				EXPECT_EQ(Coat.ShadingNormal, Base.ShadingNormal);
				EXPECT_EQ(Coat.GeometricNormal, Base.GeometricNormal);
			}
	}

	TEST(FRendererSceneViewTests, UnconstrainedViewsFitIndependentOutputs)
	{
		FSceneView View;
		View.ViewRect.X = 11;
		View.ViewRect.Y = 13;
		View.ViewRect.Width = 17;
		View.ViewRect.Height = 19;

		FSceneView MainView = View;
		MainView.SetViewRectangle({0, 0, 800, 600});
		FSceneView AuxiliaryView = View;
		AuxiliaryView.SetViewRectangle({0, 0, 320, 180});

		EXPECT_EQ(MainView.ViewRect.X, 0u);
		EXPECT_EQ(MainView.ViewRect.Y, 0u);
		EXPECT_EQ(MainView.ViewRect.Width, 800u);
		EXPECT_EQ(MainView.ViewRect.Height, 600u);
		EXPECT_EQ(AuxiliaryView.ViewRect.X, 0u);
		EXPECT_EQ(AuxiliaryView.ViewRect.Y, 0u);
		EXPECT_EQ(AuxiliaryView.ViewRect.Width, 320u);
		EXPECT_EQ(AuxiliaryView.ViewRect.Height, 180u);
		EXPECT_EQ(View.ViewRect.X, 11u);
		EXPECT_EQ(View.ViewRect.Y, 13u);
		EXPECT_EQ(View.ViewRect.Width, 17u);
		EXPECT_EQ(View.ViewRect.Height, 19u);
	}

	TEST(FRendererSceneViewTests, TranslucentSortPolicyFollowsProjectionAndOverrides)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(100.0, 100.0, 0.1, 1000.0);
		// Rotate the camera's forward axis to world +Y and translate its origin.
		View.ViewLocation = FVector3(10.0, 20.0, 30.0);
		View.ViewMatrix = FMatrix(0.0);
		View.ViewMatrix[1][0] = 1.0;
		View.ViewMatrix[0][1] = -1.0;
		View.ViewMatrix[2][2] = 1.0;
		View.ViewMatrix[3] = FVector4(-20.0, 10.0, -30.0, 1.0);
		const FVector3 Near(110.0, 25.0, 30.0);
		const FVector3 Far(10.0, 30.0, 30.0);
		{
			View.ProjectionMatrix = MakeOrthographicProjection(100.0, 100.0, 0.1, 1000.0);
			EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Near), 5.0);
			EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Far), 10.0);
			EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Near + FVector3(200.0, 0.0, 50.0)), 5.0);
			EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, FVector3(10.0, 15.0, 30.0)), -5.0);
		}
		View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::Distance;
		EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Near), 10025.0);
		View.ProjectionMatrix = MakePerspectiveProjection(60.0, 1.0, 0.1, 1000.0);
		View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::Projection;
		EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Near), 10025.0);
		EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Far), 100.0);
		View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::ViewDepth;
		EXPECT_DOUBLE_EQ(ComputeTranslucentSortDepth(View, Near), 5.0);
	}


	TEST(FRendererSceneViewTests, FixedAspectViewsAreCenteredPerOutput)
	{
		FSceneView WideView;
		WideView.AspectRatioConstraint = 16.0f / 9.0f;
		FSceneView WideResult = WideView;
		WideResult.SetViewRectangle({0, 0, 800, 600});

		EXPECT_EQ(WideResult.ViewRect.X, 0u);
		EXPECT_EQ(WideResult.ViewRect.Y, 75u);
		EXPECT_EQ(WideResult.ViewRect.Width, 800u);
		EXPECT_EQ(WideResult.ViewRect.Height, 450u);

		FSceneView TallView;
		TallView.AspectRatioConstraint = 0.5f;
		FSceneView TallResult = TallView;
		TallResult.SetViewRectangle({19, 11, 800, 600});

		EXPECT_EQ(TallResult.UnconstrainedViewRect, (FSceneViewRect{19, 11, 800, 600}));
		EXPECT_EQ(TallResult.ViewRect.X, 269u);
		EXPECT_EQ(TallResult.ViewRect.Y, 11u);
		EXPECT_EQ(TallResult.ViewRect.Width, 300u);
		EXPECT_EQ(TallResult.ViewRect.Height, 600u);
	}

	TEST(FRendererSceneViewTests, ProjectionGoldensUseForwardXAndReversedDepth)
	{
		const FMatrix Perspective =
			MakePerspectiveProjection(90.0, 2.0, 1.0, 11.0);
		const FMatrix Orthographic =
			MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		ExpectDepthMapping(Perspective, 1.0, 11.0);
		ExpectDepthMapping(Orthographic, 1.0, 11.0);

		const FVector4 PerspectiveRight =
			Perspective * FVector4(1.0, 2.0, 0.0, 1.0);
		const FVector4 PerspectiveUp =
			Perspective * FVector4(1.0, 0.0, 1.0, 1.0);
		EXPECT_NEAR(PerspectiveRight.x / PerspectiveRight.w, 1.0, 1.0e-12);
		EXPECT_NEAR(PerspectiveUp.y / PerspectiveUp.w, -1.0, 1.0e-12);
		const FVector4 OrthographicRight =
			Orthographic * FVector4(1.0, 2.0, 0.0, 1.0);
		const FVector4 OrthographicUp =
			Orthographic * FVector4(1.0, 0.0, 1.0, 1.0);
		EXPECT_NEAR(OrthographicRight.x, 1.0, 1.0e-12);
		EXPECT_NEAR(OrthographicUp.y, -1.0, 1.0e-12);
	}

	TEST(FRendererSceneViewTests,
		FiniteReversedZProjectionMatchesFrozenDepthOracle)
	{
		EXPECT_EQ(SceneDepthNear, 1.f);
		EXPECT_EQ(SceneDepthFar, 0.f);
		FMatrix Projection;
		ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
			90.0, 2.0, 1.0, 1001.0,
			Projection));
		auto DepthAt = [&Projection](double Distance) {
			const FVector4 Clip = Projection
				* FVector4(Distance, 0.0, 0.0, 1.0);
			return Clip.z / Clip.w;
		};
		EXPECT_NEAR(DepthAt(1.0), 1.0, 1.0e-12);
		EXPECT_NEAR(DepthAt(1001.0), 0.0, 1.0e-12);
		EXPECT_GT(DepthAt(500.0), DepthAt(900.0));
		EXPECT_FALSE(SceneViewProjection::BuildPerspectiveProjection(
			90.0, 2.0, 0.0, 1001.0,
			Projection));
		EXPECT_FALSE(SceneViewProjection::BuildPerspectiveProjection(
			90.0, 2.0, 1001.0, 1001.0,
			Projection));
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowReconstructsReversedZSingleAndCascadedReceivers)
	{
		FSceneView View;
		ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
			75.0, 16.0 / 9.0, 0.1, 500000.0,
			View.ProjectionMatrix));
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 1920;
		View.ViewRect.Height = 1080;
		FDirectionalLightSceneData Light;
		Light.Direction = {-0.5, -0.5, -1.0};
		Light.Intensity = 1.0f;

		for (uint32 Count : {1u, 2u, 3u})
		{
			View.Settings.DirectionalShadow.MaxCascadeCount = Count;
			View.MaterialTimeSeconds = 12.5;
			FDirectionalShadow Shadow;
			const FDirectionalLightSceneProxy Proxy(FLightComponentId(9), Light);
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Shadow));
			ASSERT_EQ(Shadow.NumCascades(), Count);
			for (uint32 Corner = 4; Corner < 8; ++Corner)
				EXPECT_NEAR(Shadow.Cascades[Count - 1].ReceiverCorners[Corner].x, 256.0, 1.0e-8);
			for (uint32 CascadeIndex = 0;
				CascadeIndex < Shadow.NumCascades(); ++CascadeIndex)
			{
				const auto& Cascade = Shadow.Cascades[CascadeIndex];
				EXPECT_EQ(Cascade.CasterView.MaterialTimeSeconds, View.MaterialTimeSeconds);
				EXPECT_GT(Cascade.FarDepth, Cascade.NearDepth);
			}
		}
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowFitsZeroToOneReceiverAndConservativeCasterVolume)
	{
		FSceneView View;
		View.ProjectionMatrix = MakePerspectiveProjection(90.0, 2.0, 1.0, 11.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
		View.ViewRect.Width = 1920;
		View.ViewRect.Height = 1080;
		FDirectionalLightSceneData Light;
		Light.Direction = {0.0, 0.0, -1.0};
		Light.Intensity = 1.0f;
		FDirectionalShadow Shadow;
		const FDirectionalLightSceneProxy Proxy(FLightComponentId(7), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Shadow));
		EXPECT_EQ(Shadow.Light->GetDesc().Id.Value, 7u);
		ASSERT_EQ(Shadow.NumCascades(), 1u);
		const auto& Cascade = Shadow.Cascades[0];
		EXPECT_EQ(Cascade.CasterView.ViewRect.Width, FSceneViewDirectionalShadowSettings::DefaultResolution);
		EXPECT_EQ(Cascade.CasterView.Settings.Mode.RasterMode, ERasterMode::Solid);
		EXPECT_TRUE(Math::IsFinite(Cascade.WorldToShadowMatrix));
		EXPECT_GT(Cascade.TexelWorldSize.x, 0.0);
		EXPECT_GT(Cascade.TexelWorldSize.y, 0.0);
		for (const FVector3& Corner : Cascade.ReceiverCorners)
		{
			const FVector4 Projected =
				Cascade.WorldToShadowMatrix * FVector4(Corner, 1.0);
			ASSERT_GT(std::abs(Projected.w), 1.0e-8);
			const FVector3 Coordinate = FVector3(Projected) / Projected.w;
			EXPECT_GE(Coordinate.x, -1.0e-9);
			EXPECT_LE(Coordinate.x, 1.0 + 1.0e-9);
			EXPECT_GE(Coordinate.y, -1.0e-9);
			EXPECT_LE(Coordinate.y, 1.0 + 1.0e-9);
			EXPECT_GE(Coordinate.z, 0.0);
			EXPECT_LE(Coordinate.z, 1.0 + 1.0e-9);
		}
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowSupportsOrthographicClampAndRejectsInvalidInputs)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 600.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
		View.ViewRect.Width = 800;
		View.ViewRect.Height = 400;
		FDirectionalLightSceneData Light;
		Light.Direction = {-0.5, -0.5, -1.0};
		Light.Intensity = 1.0f;
		FDirectionalShadow Shadow;
		const FDirectionalLightSceneProxy Proxy(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Shadow));
		for (uint32 Corner = 0; Corner < 4; ++Corner)
		{
			EXPECT_NEAR(Math::Length(Shadow.Cascades[0].ReceiverCorners[Corner + 4]
				- Shadow.Cascades[0].ReceiverCorners[Corner]),
				DirectionalShadow::DefaultDistance - 1.0, 1.0e-8);
		}
		Light.bCastShadows = false;
		const FDirectionalLightSceneProxy Disabled(FLightComponentId(1), Light);
		EXPECT_FALSE(TryPrepareDirectionalShadowView(View, Disabled, Shadow));
		Light.bCastShadows = true;
		View.ViewProjectionMatrix[0][0] =
			std::numeric_limits<double>::quiet_NaN();
		EXPECT_FALSE(TryPrepareDirectionalShadowView(View, Proxy, Shadow));
	}

	TEST(FRendererSceneViewTests, DirectionalShadowSamplerUsesFrozenComparisonTier)
	{
		const FRHISamplerDesc Sampler = MakeDirectionalShadowSamplerDesc();
		EXPECT_EQ(Sampler.MinFilter, ESamplerFilter::Linear);
		EXPECT_EQ(Sampler.MagFilter, ESamplerFilter::Linear);
		EXPECT_EQ(Sampler.AddressU, ESamplerAddressMode::ClampToBorder);
		EXPECT_EQ(Sampler.AddressV, ESamplerAddressMode::ClampToBorder);
		EXPECT_TRUE(Sampler.bEnableCompare);
		EXPECT_EQ(Sampler.CompareOp, ESamplerCompareOp::LessOrEqual);
		EXPECT_EQ(Sampler.BorderColor, ESamplerBorderColor::FloatOpaqueWhite);
		EXPECT_FLOAT_EQ(Sampler.MinLod, 0.0f);
		EXPECT_FLOAT_EQ(Sampler.MaxLod, 0.0f);
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowCascadesFitBothSidesOfEachBlend)
	{
		FSceneView View;
		View.ProjectionMatrix = MakePerspectiveProjection(90.0, 2.0, 1.0, 600.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.Settings.DirectionalShadow.MaxCascadeCount = 3u;
		FDirectionalLightSceneData Light;
		Light.Direction = {0.0, 0.0, -1.0};
		FDirectionalShadow Shadow;
		const FDirectionalLightSceneProxy Proxy(FLightComponentId(9), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Shadow));
		ASSERT_EQ(Shadow.NumCascades(), MaxDirectionalShadowCascades);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths[0], 1.0);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths[3], DirectionalShadow::DefaultDistance);
		for (uint32 Boundary = 1; Boundary < 3; ++Boundary)
		{
			const auto& Previous = Shadow.Cascades[Boundary - 1];
			const auto& Next = Shadow.Cascades[Boundary];
			EXPECT_NEAR(Next.FarDepth - Next.NearDepth,
				Light.CascadeDistributionExponent * (Previous.FarDepth - Previous.NearDepth), 1.0e-9);
			EXPECT_GT(Next.TransitionStartDepth, Previous.NearDepth);
			EXPECT_LT(Next.TransitionStartDepth, Next.NearDepth);
			EXPECT_LT(Shadow.SplitDepths[Boundary - 1],
				Shadow.SplitDepths[Boundary]);
			EXPECT_DOUBLE_EQ(Next.NearDepth, Shadow.SplitDepths[Boundary]);
			for (uint32 Corner = 0; Corner < 4; ++Corner)
			{
				const FVector3& Receiver = Next.ReceiverCorners[Corner];
				EXPECT_NEAR(Receiver.x, Next.TransitionStartDepth, 1.0e-9);
				for (const auto Layer : {Boundary - 1, Boundary})
				{
					const FVector4 Projected = Shadow.Cascades[Layer].WorldToShadowMatrix
						* FVector4(Receiver, 1.0);
					const FVector3 UVZ = FVector3(Projected) / Projected.w;
					for (uint32 Axis = 0; Axis < 3; ++Axis)
					{
						EXPECT_GE(UVZ[Axis], -1.0e-9);
						EXPECT_LE(UVZ[Axis], 1.0 + 1.0e-9);
					}
				}
			}
		}
		for (uint32 CascadeIndex = 0;
			CascadeIndex < MaxDirectionalShadowCascades; ++CascadeIndex)
		{
			const auto& Cascade = Shadow.Cascades[CascadeIndex];
			EXPECT_EQ(Cascade.CasterView.ViewProjectionMatrix,
				Cascade.CasterView.ProjectionMatrix * Cascade.CasterView.ViewMatrix);
			EXPECT_GT(Cascade.TexelWorldSize.x, 0.0);
			EXPECT_GT(Cascade.TexelWorldSize.y, 0.0);
			EXPECT_EQ(Cascade.Filter.ComparisonOperations, 9u);
			EXPECT_EQ(Cascade.Filter.GuardTexels, 2u);
		}

		for (float Ratio : {1.0f, 4.0f})
		for (float Fraction : {0.0f, 0.3f})
		for (uint32 Count : {2u, 3u})
		{
			Light.CascadeCount = Count;
			Light.CascadeDistributionExponent = Ratio;
			Light.CascadeTransitionFraction = Fraction;
			const FDirectionalLightSceneProxy Current(FLightComponentId(9), Light);
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Current, Shadow));
			for (uint32 Index = 1; Index < Count; ++Index)
			{
				const auto& Previous = Shadow.Cascades[Index - 1];
				const auto& Next = Shadow.Cascades[Index];
				const double Span = Previous.FarDepth - Previous.NearDepth;
				EXPECT_NEAR(Next.FarDepth - Next.NearDepth, Ratio * Span, 1.0e-9);
				EXPECT_NEAR(Next.NearDepth - Next.TransitionStartDepth, Fraction * Span, 1.0e-9);
				EXPECT_GT(Next.TransitionStartDepth, Previous.NearDepth);
			}
		}
	}

	TEST(FRendererSceneViewTests, DirectionalShadowClampsCountAndSplitsOrthographicDepthUniformly)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 600.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		FDirectionalLightSceneData Light;
		Light.CascadeCount = 0;
		Light.Direction = {0.0, -1.0, -1.0};
		FDirectionalShadow Single;
		const FDirectionalLightSceneProxy SingleLight(FLightComponentId(11), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, SingleLight, Single));
		EXPECT_EQ(Single.NumCascades(), 1u);

		EXPECT_DOUBLE_EQ(Single.SplitDepths[1], 256.0);
		Light.CascadeCount = 2;
		FDirectionalShadow Pair;
		const FDirectionalLightSceneProxy PairLight(FLightComponentId(11), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, PairLight, Pair, 2048));
		ASSERT_EQ(Pair.NumCascades(), 2u);
		EXPECT_EQ(Pair.Resolution, 1024u);
		EXPECT_DOUBLE_EQ(Pair.SplitDepths[1], 128.5);
		EXPECT_DOUBLE_EQ(Pair.SplitDepths[2], 256.0);

		Light.CascadeCount = 255;
		FDirectionalShadow Cascaded;
		const FDirectionalLightSceneProxy CascadeLight(FLightComponentId(11), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, CascadeLight, Cascaded));
		ASSERT_EQ(Cascaded.NumCascades(), 3u);
		EXPECT_DOUBLE_EQ(Cascaded.SplitDepths[0], 1.0);
		EXPECT_DOUBLE_EQ(Cascaded.SplitDepths[1], 86.0);
		EXPECT_DOUBLE_EQ(Cascaded.SplitDepths[2], 171.0);
		EXPECT_DOUBLE_EQ(Cascaded.SplitDepths[3], 256.0);
	}

	TEST(FRendererSceneViewTests, DirectionalShadowConfiguresResolutionDistanceAndSampling)
	{
		for (const bool bPerspective : {false, true})
		{
			FSceneView View;
			View.ProjectionMatrix = bPerspective
				? MakePerspectiveProjection(60.0, 1.0, 1.0, 300.0)
				: MakeOrthographicProjection(20.0, 20.0, 1.0, 300.0);
			View.ViewProjectionMatrix = View.ProjectionMatrix;
			View.Settings.DirectionalShadow.Resolution = 1024;
			View.Settings.DirectionalShadow.DistanceScale = 0.25f;

			const FDirectionalLightSceneProxy Light(FLightComponentId(11),
				{.Direction = {0.0, 0.0, -1.0}, .Intensity = 1.0f});

			FDirectionalShadow Shadow;
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Light, Shadow));
			EXPECT_EQ(Shadow.Resolution, 1024u);
			EXPECT_EQ(Shadow.NumCascades(), 3u);
			EXPECT_DOUBLE_EQ(Shadow.SplitDepths.back(), 64.0);
			Shadow.Target.Layout = FDirectionalShadowMapLayout::MakeAtlas(Shadow.Resolution, Shadow.NumCascades(), 8192);
			const auto Uniform = BuildViewLightingUniform(View, Shadow);
			for (uint32 Index = 0; Index < Shadow.NumCascades(); ++Index)
			{
				const auto& Cascade = Shadow.Cascades[Index];
				EXPECT_EQ(Cascade.CasterView.ViewRect.Width, 1024u);
				EXPECT_EQ(Cascade.CasterView.ViewRect.Height, 1024u);
				EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Cascades[Index].Filter.x, 1.0f / 3072.0f);
				EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Cascades[Index].ValidRegion.x,
					(1024.0f * Index + 2.0f) / 3072.0f);
			}
			View.Settings.DirectionalShadow.Resolution = 2048;
			FDirectionalShadow Limited;
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Light, Limited, 2048));
			EXPECT_EQ(Limited.Resolution, 1024u);
			EXPECT_EQ(Limited.Cascades[0].WorldToShadowMatrix, Shadow.Cascades[0].WorldToShadowMatrix);
			FDirectionalShadow Larger;
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Light, Larger));
			EXPECT_EQ(Shadow.SplitDepths, Larger.SplitDepths);
			EXPECT_GT(Shadow.Cascades[0].TexelWorldSize.x, Larger.Cascades[0].TexelWorldSize.x);
			View.Settings.DirectionalShadow.DistanceScale = 2.0f;
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Light, Larger));
			EXPECT_NEAR(Larger.SplitDepths.back(), 300.0, 1.0e-8);
		}
	}

	TEST(FRendererSceneViewTests, DirectionalShadowBoundsConfigurationAndRestoresInvalidDefaults)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(20.0, 20.0, 0.1, 10000.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		FDirectionalLightSceneData Light;
		Light.Direction = {0.0, 0.0, -1.0};
		FDirectionalShadow Shadow;
		for (double Distance : {0.0, -1.0, std::numeric_limits<double>::infinity(),
			std::numeric_limits<double>::quiet_NaN()})
		{
			View.Settings.DirectionalShadow.Resolution = 0;
			Light.ShadowDistance = Distance;
			const FDirectionalLightSceneProxy Invalid(FLightComponentId(11), Light);
			ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Invalid, Shadow));
			EXPECT_EQ(Shadow.Resolution, 2048u);
			EXPECT_DOUBLE_EQ(Shadow.SplitDepths.back(), 256.0);
		}
		View.Settings.DirectionalShadow.Resolution = 1;
		Light.ShadowDistance = 0.5;
		const FDirectionalLightSceneProxy Near(FLightComponentId(11), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Near, Shadow));
		EXPECT_EQ(Shadow.Resolution, FSceneViewDirectionalShadowSettings::MinimumResolution);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths.back(), DirectionalShadow::MinDistance);
		View.Settings.DirectionalShadow.Resolution = std::numeric_limits<uint32>::max();
		Light.ShadowDistance = 1.0e20;
		const FDirectionalLightSceneProxy Far(FLightComponentId(11), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Far, Shadow));
		EXPECT_EQ(Shadow.Resolution, FSceneViewDirectionalShadowSettings::MaximumResolution);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths.back(), DirectionalShadow::MaxDistance);
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowFilterTiersHaveExactMetadataAndInvalidFallback)
	{
		const FDirectionalShadowFilter Low = PrepareDirectionalShadowFilter(
			EDirectionalShadowFilterQuality::Low);
		EXPECT_EQ(Low.Quality, EDirectionalShadowFilterQuality::Low);
		EXPECT_EQ(Low.ComparisonOperations, 1u);
		EXPECT_EQ(Low.GuardTexels, 2u);
		EXPECT_FLOAT_EQ(Low.FootprintRadiusTexels, 0.5f);
		EXPECT_FALSE(Low.bUsedInvalidQualityFallback);

		const FDirectionalShadowFilter Medium = PrepareDirectionalShadowFilter(
			EDirectionalShadowFilterQuality::Medium);
		EXPECT_EQ(Medium.Quality, EDirectionalShadowFilterQuality::Medium);
		EXPECT_EQ(Medium.ComparisonOperations, 9u);
		EXPECT_EQ(Medium.GuardTexels, 2u);
		EXPECT_FLOAT_EQ(Medium.FootprintRadiusTexels, 1.5f);

		const FDirectionalShadowFilter High = PrepareDirectionalShadowFilter(
			EDirectionalShadowFilterQuality::High);
		EXPECT_EQ(High.Quality, EDirectionalShadowFilterQuality::High);
		EXPECT_EQ(High.ComparisonOperations, 25u);
		EXPECT_EQ(High.GuardTexels, 3u);
		EXPECT_FLOAT_EQ(High.FootprintRadiusTexels, 2.5f);

		const FDirectionalShadowFilter Invalid = PrepareDirectionalShadowFilter(
			static_cast<EDirectionalShadowFilterQuality>(255));
		EXPECT_EQ(Invalid.Quality, EDirectionalShadowFilterQuality::Low);
		EXPECT_EQ(Invalid.ComparisonOperations, 1u);
		EXPECT_EQ(Invalid.GuardTexels, 2u);
		EXPECT_FLOAT_EQ(Invalid.FootprintRadiusTexels, 0.5f);
		EXPECT_TRUE(Invalid.bUsedInvalidQualityFallback);
	}

	TEST(FRendererSceneViewTests,
		ForwardLightingKeepsLightWhenShadowAtlasDoesNotFit)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 64;
		View.ViewRect.Height = 64;

		const FDirectionalLightSceneProxy Light(FLightComponentId(4),
			{.Direction = {0.0, 0.0, -1.0}, .Intensity = 1.0f});

		FDirectionalShadow Shadow;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(
			View, Light, Shadow));
		Shadow.Target.Layout = FDirectionalShadowMapLayout::MakeAtlas(Shadow.Resolution, Shadow.NumCascades(), 8192);
		const auto Enabled = BuildViewLightingUniform(View, Shadow);
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Control.x, 1.0f);
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].TexelBias.z,
			Shadow.Cascades[0].Bias.ComparisonDepth);
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].Filter.x,
			1.0f / static_cast<float>(3 * FSceneViewDirectionalShadowSettings::DefaultResolution));
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].Filter.y,
			1.0f / static_cast<float>(FSceneViewDirectionalShadowSettings::DefaultResolution));
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].Filter.z,
			static_cast<float>(EDirectionalShadowFilterQuality::Medium));
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].Filter.w, 1.5f);
		EXPECT_FLOAT_EQ(Enabled.DirectionalShadow.Cascades[0].ValidRegion.x,
			2.0f / static_cast<float>(3 * FSceneViewDirectionalShadowSettings::DefaultResolution));

		Shadow.Target.Layout = FDirectionalShadowMapLayout::MakeAtlas(
			Shadow.Resolution, Shadow.NumCascades(), Shadow.Resolution);
		const auto Unavailable = BuildViewLightingUniform(View, Shadow);
		EXPECT_FLOAT_EQ(Unavailable.DirectionalShadow.Control.x, 0.0f);
		EXPECT_EQ(Unavailable.HasDirectionalLight, 1u);
		const FViewLightingUniform Disabled = BuildViewLightingUniform(
			&Light, View);
		EXPECT_FLOAT_EQ(Disabled.DirectionalShadow.Control.x, 0.0f);
	}

	TEST(FRendererSceneViewTests, DirectionalLightBiasReachesEveryCascadeAndUniform)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 64;
		View.ViewRect.Height = 64;

		const FDirectionalLightSceneProxy Light(FLightComponentId(4),
			{.Direction = {0.0, 0.0, -1.0}, .Intensity = 1.0f});
		FDirectionalShadow Baseline;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Light, Baseline));
		auto TunedData = Light.GetData();
		TunedData.ShadowBias = {0.5f, 0.25f, 0.5f};
		const FDirectionalLightSceneProxy TunedLight(Light.GetDesc(), TunedData);

		FDirectionalShadow Tuned;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, TunedLight, Tuned));
		Tuned.Target.Layout = FDirectionalShadowMapLayout::MakeAtlas(Tuned.Resolution, Tuned.NumCascades(), 8192);
		const auto Uniform = BuildViewLightingUniform(View, Tuned);
		for (uint32 Index = 0; Index < Tuned.NumCascades(); ++Index)
		{
			const auto& Bias = Tuned.Cascades[Index].Bias;
			const auto& Cascade = Baseline.Cascades[Index];
			const double DepthScale = Cascade.CasterView.ProjectionMatrix[2][2];
			ASSERT_GT(DepthScale, 0.0);
			const double WorldBias = Cascade.Bias.ComparisonDepth / DepthScale;
			EXPECT_GT(WorldBias, 0.0);
			EXPECT_LE(WorldBias, Cascade.Filter.FootprintRadiusTexels * Math::Length(Cascade.TexelWorldSize) * 1.000001);
			EXPECT_FLOAT_EQ(Bias.RasterConstant, Baseline.Cascades[Index].Bias.RasterConstant * 0.5f);
			EXPECT_FLOAT_EQ(Bias.RasterSlope, Baseline.Cascades[Index].Bias.RasterSlope * 0.25f);
			EXPECT_FLOAT_EQ(Bias.ComparisonDepth, Baseline.Cascades[Index].Bias.ComparisonDepth * 0.5f);
			EXPECT_GT(Bias.NormalWorld, 0.0f);
			EXPECT_LE(Bias.NormalWorld, DirectionalShadowMaximumNormalOffset);
			EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Cascades[Index].TexelBias.z, Bias.ComparisonDepth);
			EXPECT_FLOAT_EQ(Uniform.DirectionalShadow.Cascades[Index].TexelBias.w, Bias.NormalWorld);
			EXPECT_FLOAT_EQ(Baseline.Cascades[Index].Bias.NormalWorld, 0.0f);
		}
		const auto Disabled = CalculateDirectionalShadowBias({0.125, 0.125}, {0.0f, 0.0f, 0.0f});
		EXPECT_FLOAT_EQ(Disabled.RasterConstant, 0.0f);
		EXPECT_FLOAT_EQ(Disabled.RasterSlope, 0.0f);
		EXPECT_FLOAT_EQ(Disabled.ComparisonDepth, 0.0f);
		const auto Bounded = CalculateDirectionalShadowBias({0.125, 0.125}, {9.0f, -1.0f, 9.0f});
		EXPECT_FLOAT_EQ(Bounded.RasterConstant, 5.0f);
		EXPECT_FLOAT_EQ(Bounded.RasterSlope, 0.0f);
		EXPECT_FLOAT_EQ(Bounded.NormalWorld, DirectionalShadowMaximumNormalOffset);
		EXPECT_TRUE(Bounded.bTotalClamped);
		const auto Fallback = CalculateDirectionalShadowBias({0.125, 0.125},
			{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
				std::numeric_limits<float>::quiet_NaN()});
		EXPECT_TRUE(Fallback.bUsedFallback);
		EXPECT_FLOAT_EQ(Fallback.RasterConstant, 1.25f);
		EXPECT_FLOAT_EQ(Fallback.RasterSlope, 1.375f);
		EXPECT_FLOAT_EQ(Fallback.ComparisonDepth, DirectionalShadowComparisonDepthBias);
		EXPECT_FLOAT_EQ(Fallback.NormalWorld, 0.0f);
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowRasterBiasUsesTexelSize)
	{
		const auto Bias = CalculateDirectionalShadowBias({0.125, 0.0625});
		EXPECT_FLOAT_EQ(Bias.RasterConstant, 1.25f);
		EXPECT_FLOAT_EQ(Bias.RasterSlope, 1.375f);
		EXPECT_FLOAT_EQ(Bias.RasterClamp, 3.0f);

		const auto Coarse = CalculateDirectionalShadowBias({0.25, 1.0});
		EXPECT_FLOAT_EQ(Coarse.RasterConstant, 1.5f);
		EXPECT_FLOAT_EQ(Coarse.RasterSlope, 2.0f);
		EXPECT_FLOAT_EQ(Coarse.RasterClamp, 4.0f);

		const auto Invalid = CalculateDirectionalShadowBias(
			{std::numeric_limits<double>::quiet_NaN(), 0.125});
		EXPECT_TRUE(Invalid.bUsedFallback);
		EXPECT_FLOAT_EQ(Invalid.RasterConstant, DirectionalShadowDepthBiasConstant);
		EXPECT_FLOAT_EQ(Invalid.RasterSlope, DirectionalShadowDepthBiasSlope);
		EXPECT_FLOAT_EQ(Invalid.RasterClamp, DirectionalShadowDepthBiasClamp);
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowDiagnosticIdentityIsPreparedPerView)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 64;
		View.ViewRect.Height = 64;
		FDirectionalLightSceneData Light;
		Light.Direction = {0.0, 0.0, -1.0};
		FDirectionalShadow First;
		View.Settings.DirectionalShadow.DiagnosticMode =
			EDirectionalShadowDiagnosticMode::ReceiverBiased;
		const FDirectionalLightSceneProxy Proxy(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, First));
		FDirectionalShadow Second;
		View.Settings.DirectionalShadow.DiagnosticMode =
			EDirectionalShadowDiagnosticMode::TexelGrid;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Second));
		EXPECT_EQ(First.DiagnosticMode,
			EDirectionalShadowDiagnosticMode::ReceiverBiased);
		EXPECT_EQ(Second.DiagnosticMode,
			EDirectionalShadowDiagnosticMode::TexelGrid);
		FDirectionalShadow Invalid;
		View.Settings.DirectionalShadow.DiagnosticMode =
			static_cast<EDirectionalShadowDiagnosticMode>(255);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Invalid));
		EXPECT_EQ(Invalid.DiagnosticMode,
			EDirectionalShadowDiagnosticMode::Lit);
	}

	TEST(FRendererSceneViewTests,
		DirectionalShadowFilterIdentityIsPreparedAndIsolatedPerView)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 64;
		View.ViewRect.Height = 64;
		FDirectionalLightSceneData Light;
		Light.Direction = {0.0, 0.0, -1.0};

		View.Settings.DirectionalShadow.FilterQuality =
			EDirectionalShadowFilterQuality::High;
		FDirectionalShadow High;
		const FDirectionalLightSceneProxy Proxy(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, High));
		View.Settings.DirectionalShadow.FilterQuality =
			EDirectionalShadowFilterQuality::Low;
		FDirectionalShadow Low;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Low));
		View.Settings.DirectionalShadow.FilterQuality =
			static_cast<EDirectionalShadowFilterQuality>(255);
		FDirectionalShadow Invalid;
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, Proxy, Invalid));

		EXPECT_EQ(High.Cascades[0].Filter.Quality,
			EDirectionalShadowFilterQuality::High);
		EXPECT_EQ(High.Cascades[0].Filter.GuardTexels, 3u);
		EXPECT_EQ(Low.Cascades[0].Filter.Quality,
			EDirectionalShadowFilterQuality::Low);
		EXPECT_EQ(Low.Cascades[0].Filter.GuardTexels, 2u);
		EXPECT_EQ(Invalid.Cascades[0].Filter.Quality,
			EDirectionalShadowFilterQuality::Low);
		EXPECT_TRUE(Invalid.Cascades[0].Filter.bUsedInvalidQualityFallback);
		EXPECT_NE(High.Cascades[0].TexelWorldSize,
			Low.Cascades[0].TexelWorldSize);
	}

	TEST(FRendererSceneViewTests, FrustumGoldensKeepContactAndRejectOnlyFullyOutsideBounds)
	{
		auto ExpectClassification = [](
			const FMatrix& Projection,
			const FBox& Bounds,
			EViewBoundsClassification Expected) {
			FViewFrustum Frustum;
			ASSERT_TRUE(TryBuildViewFrustum(Projection, Frustum));
			EXPECT_EQ(ClassifyWorldBounds(Frustum, Bounds), Expected);
		};
		const FMatrix Perspective =
			MakePerspectiveProjection(90.0, 2.0, 1.0, 11.0);
		ExpectClassification(
			Perspective,
			FBox({2.0, -0.5, -0.5}, {3.0, 0.5, 0.5}),
			EViewBoundsClassification::Inside);
		ExpectClassification(
			Perspective,
			FBox({1.0, -0.25, -0.25}, {2.0, 0.25, 0.25}),
			EViewBoundsClassification::Intersecting);
		for (const FBox& Outside : std::to_array<FBox>({
				FBox({0.1, -0.1, -0.1}, {0.5, 0.1, 0.1}),
				FBox({12.0, -0.1, -0.1}, {13.0, 0.1, 0.1}),
				FBox({2.0, -8.0, -0.5}, {3.0, -7.0, 0.5}),
				FBox({2.0, 7.0, -0.5}, {3.0, 8.0, 0.5}),
				FBox({2.0, -0.5, -6.0}, {3.0, 0.5, -5.0}),
				FBox({2.0, -0.5, 5.0}, {3.0, 0.5, 6.0})}))
		{
			ExpectClassification(
				Perspective,
				Outside,
				EViewBoundsClassification::Outside);
		}

		const FMatrix Orthographic =
			MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		ExpectClassification(
			Orthographic,
			FBox({2.0, -0.5, -0.5}, {3.0, 0.5, 0.5}),
			EViewBoundsClassification::Inside);
		for (const FBox& Outside : std::to_array<FBox>({
				FBox({0.1, -0.1, -0.1}, {0.5, 0.1, 0.1}),
				FBox({12.0, -0.1, -0.1}, {13.0, 0.1, 0.1}),
				FBox({2.0, -4.0, -0.5}, {3.0, -3.0, 0.5}),
				FBox({2.0, 3.0, -0.5}, {3.0, 4.0, 0.5}),
				FBox({2.0, -0.5, -3.0}, {3.0, 0.5, -2.0}),
				FBox({2.0, -0.5, 2.0}, {3.0, 0.5, 3.0})}))
		{
			ExpectClassification(
				Orthographic,
				Outside,
				EViewBoundsClassification::Outside);
		}

		FViewFrustum Frustum;
		ASSERT_TRUE(TryBuildViewFrustum(Perspective, Frustum));
		EXPECT_EQ(
			ClassifyWorldBounds(Frustum, FBox{}),
			EViewBoundsClassification::InvalidBounds);
		FMatrix InvalidProjection = Perspective;
		InvalidProjection[0][0] = std::numeric_limits<double>::quiet_NaN();
		EXPECT_FALSE(TryBuildViewFrustum(InvalidProjection, Frustum));
	}

	TEST(FRendererSceneViewTests, ProjectedSizeUsesFittedContentAndSupportsOrthographicViews)
	{
		FSceneView PerspectiveView;
		PerspectiveView.ProjectionMatrix =
			MakePerspectiveProjection(90.0, 2.0, 1.0, 11.0);
		PerspectiveView.ViewProjectionMatrix =
			PerspectiveView.ProjectionMatrix;
		PerspectiveView.ViewRect.Width = 1600;
		PerspectiveView.ViewRect.Height = 800;
		const FBox PerspectiveBounds({5.0, -1.0, -1.0}, {5.0, 1.0, 1.0});
		const FProjectedScreenSizeResult LargeOutput =
			ComputeProjectedScreenSize(PerspectiveView, PerspectiveBounds);
		PerspectiveView.ViewRect.Width = 800;
		PerspectiveView.ViewRect.Height = 400;
		const FProjectedScreenSizeResult SmallOutput =
			ComputeProjectedScreenSize(PerspectiveView, PerspectiveBounds);
		ASSERT_EQ(LargeOutput.Status, EProjectedScreenSizeStatus::Valid);
		ASSERT_EQ(SmallOutput.Status, EProjectedScreenSizeStatus::Valid);
		EXPECT_NEAR(LargeOutput.NormalizedScreenSize, 0.2f, 1.0e-6f);
		EXPECT_FLOAT_EQ(
			LargeOutput.NormalizedScreenSize,
			SmallOutput.NormalizedScreenSize);

		FSceneView OrthographicView;
		OrthographicView.ProjectionMatrix =
			MakeOrthographicProjection(2.0, 1.0, 1.0, 11.0);
		OrthographicView.ViewProjectionMatrix =
			OrthographicView.ProjectionMatrix;
		OrthographicView.ViewRect.Width = 1600;
		OrthographicView.ViewRect.Height = 800;
		const FProjectedScreenSizeResult OrthographicSize =
			ComputeProjectedScreenSize(
				OrthographicView,
				FBox({5.0, -0.5, -0.5}, {5.0, 0.5, 0.5}));
		ASSERT_EQ(OrthographicSize.Status, EProjectedScreenSizeStatus::Valid);
		EXPECT_NEAR(OrthographicSize.NormalizedScreenSize, 0.5f, 1.0e-6f);

		const FProjectedScreenSizeResult NearCrossing =
			ComputeProjectedScreenSize(
				PerspectiveView,
				FBox({0.5, -0.25, -0.25}, {1.5, 0.25, 0.25}));
		EXPECT_FLOAT_EQ(NearCrossing.NormalizedScreenSize, 1.0f);
		EXPECT_EQ(
			NearCrossing.Status,
			EProjectedScreenSizeStatus::NearPlaneOrCameraCrossing);
	}

	TEST(FRendererSceneViewTests, OrthographicBoxProjectionPreservesCornerSizeAndNearPlane)
	{
		FSceneView View;
		View.ViewRect.Width = 1600;
		View.ViewRect.Height = 900;
		View.ProjectionMatrix = FMatrix(1.0);
		View.ViewProjectionMatrix = FMatrix(1.0);
		const auto Check = [&](const FBox& Box) {
			// Homogeneous scaling is exact in binary; non-unit w exercises the
			// general eight-corner projection with the same NDC and near plane.
			FSceneView Reference = View;
			Reference.ViewProjectionMatrix *= 2.0;
			const auto Expected = ComputeProjectedScreenSize(Reference, Box);
			const auto Actual = ComputeProjectedScreenSize(View, Box);
			EXPECT_EQ(Actual.Status, Expected.Status);
			EXPECT_EQ(Actual.NormalizedScreenSize, Expected.NormalizedScreenSize);
		};
		{
			for (double Offset : {-1.0e-12, 0.0, 1.0e-12})
			{
				const double Near = PlaneTouchRelativeEpsilon + Offset;
				const double Z = 1.0 - Near;
				Check(FBox({-1.0, -1.0, Z}, {1.0, 1.0, Z}));
			}
		}
		Check(FBox{});
		for (float Size : {std::nextafter(0.5f, 0.0f), 0.5f, std::nextafter(0.5f, 1.0f)})
			Check(FBox({0.0, -Size, 0.5}, {0.0, Size, 0.5}));
		View.ViewProjectionMatrix[0][0] = -0.25;
		View.ViewProjectionMatrix[1][0] = 0.75;
		View.ViewProjectionMatrix[1][2] = 0.125;
		Check(FBox({-0.25, -0.125, 0.1}, {0.375, 0.25, 0.5}));
		Check(FBox({0.0, 0.0, 0.5}, {0.0, 0.0, 0.5}));
		for (int Index = 0; Index < 256; ++Index)
		{
			const double S = (Index + 1.0) / 512.0;
			Check(FBox({-S, -S * 0.5, -0.25}, {S * 0.25, S, 0.75 + S}));
		}
		// A projected width much smaller than the translated screen coordinate
		// can round away in the reference even with finite world bounds.
		View.ViewProjectionMatrix[3][0] = 1.0e16;
		Check(FBox({0.0, 0.0, 0.5}, {1.0, 0.0, 0.5}));
		View.ViewRect.Width = 0;
		Check(FBox({0.0, 0.0, 0.5}, {1.0, 1.0, 0.5}));
	}

	TEST(FRendererSceneViewTests, LODGoldensFreezeDefaultsEqualityAndAvailabilityFallback)
	{
		const std::vector<float> ScreenSizes =
			MakeDefaultStaticMeshLODScreenSizes(3);
		ASSERT_EQ(ScreenSizes, (std::vector<float>{0.5f, 0.25f, 0.0f}));
		ASSERT_TRUE(ValidateStaticMeshLODScreenSizes(ScreenSizes));
		std::array<FStaticMeshLODResources, 3> LODResources;
		for (size_t LODIndex = 0; LODIndex < LODResources.size(); ++LODIndex)
		{
			LODResources[LODIndex].ScreenSize = ScreenSizes[LODIndex];
		}
		EXPECT_EQ(SelectStaticMeshLOD(0.5f, LODResources), 0u);
		EXPECT_EQ(SelectStaticMeshLOD(0.49f, LODResources), 1u);
		EXPECT_EQ(SelectStaticMeshLOD(0.25f, LODResources), 1u);
		EXPECT_EQ(SelectStaticMeshLOD(0.24f, LODResources), 2u);
		EXPECT_EQ(
			SelectStaticMeshLOD(std::numeric_limits<float>::quiet_NaN(), LODResources),
			0u);
		auto Selection = CaptureStaticMeshLODSelection(LODResources);
		for (float Size : {0.0f, 0.24f, 0.25f, 0.49f, 0.5f, 1.0f,
			std::numeric_limits<float>::quiet_NaN()})
			EXPECT_EQ(SelectStaticMeshLOD(Size, Selection), SelectStaticMeshLOD(Size, LODResources));
		for (uint32 Requested : {0u, 1u, 2u, 3u, InvalidStaticMeshLODIndex})
			EXPECT_EQ(ResolveAvailableStaticMeshLOD(Requested, Selection), ResolveAvailableStaticMeshLOD(Requested, LODResources));
		Selection[2].bReadyForRendering = true;
		const auto FrozenLODs = Selection;
		EXPECT_EQ(
			ResolveAvailableStaticMeshLOD(
				1, Selection),
			2u);
		Selection[0].bReadyForRendering = true;
		Selection[2].bReadyForRendering = false;
		EXPECT_EQ(ResolveAvailableStaticMeshLOD(1, FrozenLODs), 2u);
		EXPECT_EQ(ResolveAvailableStaticMeshLOD(1, Selection), 0u);
		EXPECT_EQ(
			ResolveAvailableStaticMeshLOD(
				2, Selection),
			0u);
		Selection[0].bReadyForRendering = false;
		EXPECT_EQ(
			ResolveAvailableStaticMeshLOD(
				0, Selection),
			InvalidStaticMeshLODIndex);

		struct FDistinctGeometryLOD
		{
			std::vector<FVector3> Positions;
			std::vector<uint32> Indices;

			auto GetLocalBounds() const -> FBox
			{
				FBox Bounds;
				for (const FVector3& Position : Positions)
				{
					Bounds.AddPoint(Position);
				}
				return Bounds;
			}

			auto GetTriangleCount() const -> uint32
			{
				return static_cast<uint32>(Indices.size() / 3);
			}
		};
		const std::array<FDistinctGeometryLOD, 3> MeshLODs{{
			{{{-1.0, -1.0, 0.0},
			  {1.0, -1.0, 0.0},
			  {1.0, 1.0, 0.0},
			  {-1.0, 1.0, 0.0},
			  {0.0, 0.0, 0.0}},
			 {0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4}},
			{{{-1.0, -1.0, 0.0},
			  {1.0, -1.0, 0.0},
			  {1.0, 1.0, 0.0},
			  {-1.0, 1.0, 0.0}},
			 {0, 1, 2, 0, 2, 3}},
			{{{-1.0, -1.0, 0.0},
			  {1.0, -1.0, 0.0},
			  {0.0, 1.0, 0.0}},
			 {0, 1, 2}}}};
		EXPECT_EQ(
			MeshLODs[SelectStaticMeshLOD(0.6f, LODResources)].GetTriangleCount(),
			4u);
		EXPECT_EQ(
			MeshLODs[SelectStaticMeshLOD(0.3f, LODResources)].GetTriangleCount(),
			2u);
		EXPECT_EQ(
			MeshLODs[SelectStaticMeshLOD(0.1f, LODResources)].GetTriangleCount(),
			1u);
		const FBox LOD0Bounds = MeshLODs[0].GetLocalBounds();
		const FBox LOD2Bounds = MeshLODs[2].GetLocalBounds();
		EXPECT_DOUBLE_EQ(
			LOD0Bounds.Min.x,
			LOD2Bounds.Min.x);
		EXPECT_DOUBLE_EQ(
			LOD0Bounds.Max.y,
			LOD2Bounds.Max.y);
	}

	TEST(FRendererSceneViewTests, ShadowQualityLimitsLightRequestsAndKeepsContactDebugOutOfMapSampling)
	{
		FSceneView View;
		View.ProjectionMatrix = MakeOrthographicProjection(20.0, 20.0, 1.0, 600.0);
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		auto& Quality = View.Settings.DirectionalShadow;
		FDirectionalLightSceneData Light;
		FDirectionalShadow Shadow;
		const FDirectionalLightSceneProxy DefaultLight(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, DefaultLight, Shadow));
		EXPECT_EQ(Shadow.NumCascades(), 3u);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths[3], 256.0);
		EXPECT_FLOAT_EQ(Shadow.ContactShadowLength, 0.0f);

		Light.ShadowDistance = 120.0;
		Light.ContactShadowLength = 0.35f;
		Quality.MaxCascadeCount = 2;
		Quality.DistanceScale = 0.5f;
		Quality.DiagnosticMode = EDirectionalShadowDiagnosticMode::ContactShadowContribution;
		const FDirectionalLightSceneProxy PairLight(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, PairLight, Shadow));
		EXPECT_EQ(Shadow.NumCascades(), 2u);
		EXPECT_DOUBLE_EQ(Shadow.SplitDepths[2], 60.0);
		EXPECT_EQ(Shadow.DiagnosticMode, EDirectionalShadowDiagnosticMode::Lit);
		EXPECT_FLOAT_EQ(Shadow.ContactShadowLength, 0.35f);

		Light.CascadeCount = 1;
		Quality.bAllowContactShadows = false;
		const FDirectionalLightSceneProxy SingleLight(FLightComponentId(1), Light);
		ASSERT_TRUE(TryPrepareDirectionalShadowView(View, SingleLight, Shadow));
		EXPECT_EQ(Shadow.NumCascades(), 1u);
		EXPECT_FLOAT_EQ(Shadow.ContactShadowLength, 0.0f);
		Quality.bEnabled = false;
		EXPECT_FALSE(TryPrepareDirectionalShadowView(View, SingleLight, Shadow));
	}
} // namespace Durin
