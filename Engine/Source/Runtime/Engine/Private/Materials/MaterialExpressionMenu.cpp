#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"

namespace Durin
{
	auto DMaterialExpressionCollectionParameter::GetCreationName() const -> std::string_view { return "Collection Parameter"; }
	auto DMaterialExpressionCollectionParameter::GetCreationDescription() const -> std::string_view { return "Reads a numeric value from a material parameter collection in the current world."; }
	auto DMaterialExpressionCollectionParameter::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionScalarConstant::GetCreationName() const -> std::string_view { return "Constant"; }
	auto DMaterialExpressionScalarConstant::GetCreationDescription() const -> std::string_view { return "A literal numeric value. Choose Float, Float2, Float3, or Float4 from the node type menu."; }
	auto DMaterialExpressionScalarConstant::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionVector2Constant::GetCreationName() const -> std::string_view { return "Constant"; }
	auto DMaterialExpressionVector2Constant::GetCreationDescription() const -> std::string_view { return "A literal numeric value. Choose Float, Float2, Float3, or Float4 from the node type menu."; }
	auto DMaterialExpressionVector2Constant::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionVector3Constant::GetCreationName() const -> std::string_view { return "Constant"; }
	auto DMaterialExpressionVector3Constant::GetCreationDescription() const -> std::string_view { return "A literal numeric value. Choose Float, Float2, Float3, or Float4 from the node type menu."; }
	auto DMaterialExpressionVector3Constant::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionVector4Constant::GetCreationName() const -> std::string_view { return "Constant"; }
	auto DMaterialExpressionVector4Constant::GetCreationDescription() const -> std::string_view { return "A literal numeric value. Choose Float, Float2, Float3, or Float4 from the node type menu."; }
	auto DMaterialExpressionVector4Constant::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionPrimitiveCustomData::GetCreationName() const -> std::string_view { return "Custom Primitive Data"; }
	auto DMaterialExpressionPrimitiveCustomData::GetCreationDescription() const -> std::string_view { return "Reads indexed numeric channels shared by the primitive's instances."; }
	auto DMaterialExpressionPrimitiveCustomData::GetMenuCategory() const -> std::string_view { return "Inputs"; }
	auto DMaterialExpressionPrimitiveCustomData::GetKeywords() const -> std::string_view { return "CPD"; }

	auto DMaterialExpressionInstanceCustomData::GetCreationName() const -> std::string_view { return "Per Instance Custom Data"; }
	auto DMaterialExpressionInstanceCustomData::GetCreationDescription() const -> std::string_view { return "Reads indexed numeric channels of the current stable mesh instance."; }
	auto DMaterialExpressionInstanceCustomData::GetMenuCategory() const -> std::string_view { return "Inputs"; }
	auto DMaterialExpressionInstanceCustomData::GetKeywords() const -> std::string_view { return "PICD"; }

	auto DMaterialExpressionFunctionCall::GetCreationName() const -> std::string_view { return "Function Call"; }
	auto DMaterialExpressionFunctionCall::GetCreationDescription() const -> std::string_view { return "Evaluates a material function with its bound inputs."; }
	auto DMaterialExpressionFunctionCall::GetMenuCategory() const -> std::string_view { return "Functions"; }

	auto DMaterialExpressionFunctionInput::GetCreationName() const -> std::string_view { return "Function Input"; }
	auto DMaterialExpressionFunctionInput::GetCreationDescription() const -> std::string_view { return "Reads an input from the function signature."; }
	auto DMaterialExpressionFunctionInput::GetMenuCategory() const -> std::string_view { return "Functions"; }

	auto DMaterialExpressionFunctionOutput::GetCreationName() const -> std::string_view { return "Function Output"; }
	auto DMaterialExpressionFunctionOutput::GetCreationDescription() const -> std::string_view { return "Publishes a value through the function signature."; }
	auto DMaterialExpressionFunctionOutput::GetMenuCategory() const -> std::string_view { return "Functions"; }

	auto DMaterialExpressionMakeMaterialAttributes::GetCreationName() const -> std::string_view { return "Make Material Attributes"; }
	auto DMaterialExpressionMakeMaterialAttributes::GetCreationDescription() const -> std::string_view { return "Constructs typed material attributes using the shared property definitions."; }
	auto DMaterialExpressionMakeMaterialAttributes::GetMenuCategory() const -> std::string_view { return "Surface"; }

	auto DMaterialExpressionGetMaterialAttributes::GetCreationName() const -> std::string_view { return "Get Material Attributes"; }
	auto DMaterialExpressionGetMaterialAttributes::GetCreationDescription() const -> std::string_view { return "Reads selected typed material attributes."; }
	auto DMaterialExpressionGetMaterialAttributes::GetMenuCategory() const -> std::string_view { return "Surface"; }

	auto DMaterialExpressionSetMaterialAttributes::GetCreationName() const -> std::string_view { return "Set Material Attributes"; }
	auto DMaterialExpressionSetMaterialAttributes::GetCreationDescription() const -> std::string_view { return "Overrides connected attributes on the incoming surface. An open surface input uses the material attribute defaults."; }
	auto DMaterialExpressionSetMaterialAttributes::GetMenuCategory() const -> std::string_view { return "Surface"; }

	auto DMaterialExpressionBlendMaterialAttributes::GetCreationName() const -> std::string_view { return "Blend Material Attributes"; }
	auto DMaterialExpressionBlendMaterialAttributes::GetCreationDescription() const -> std::string_view { return "Linearly blends material attributes using Alpha, which defaults to zero."; }
	auto DMaterialExpressionBlendMaterialAttributes::GetMenuCategory() const -> std::string_view { return "Surface"; }

	auto DMaterialExpressionScalarParameter::GetCreationName() const -> std::string_view { return "Scalar Parameter"; }
	auto DMaterialExpressionScalarParameter::GetCreationDescription() const -> std::string_view { return "Create a new numeric parameter exposed to material instances."; }
	auto DMaterialExpressionScalarParameter::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionWorldPosition::GetCreationName() const -> std::string_view { return "World Position"; }
	auto DMaterialExpressionWorldPosition::GetCreationDescription() const -> std::string_view { return "Surface position relative to the current view origin (Float3)."; }
	auto DMaterialExpressionWorldPosition::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionTime::GetCreationName() const -> std::string_view { return "Time"; }
	auto DMaterialExpressionTime::GetCreationDescription() const -> std::string_view { return "Elapsed real time in seconds (Float), updated every rendered view."; }
	auto DMaterialExpressionTime::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionCameraPosition::GetCreationName() const -> std::string_view { return "Camera Position"; }
	auto DMaterialExpressionCameraPosition::GetCreationDescription() const -> std::string_view { return "Active pass camera position in translated world space; zero at the view origin (Float3)."; }
	auto DMaterialExpressionCameraPosition::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionCameraVector::GetCreationName() const -> std::string_view { return "Camera Vector"; }
	auto DMaterialExpressionCameraVector::GetCreationDescription() const -> std::string_view { return "Direction from the fragment to the active pass camera (Float3)."; }
	auto DMaterialExpressionCameraVector::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionProceduralSkyRadiance::GetCreationName() const -> std::string_view { return "Procedural Sky Radiance"; }
	auto DMaterialExpressionProceduralSkyRadiance::GetCreationDescription() const -> std::string_view { return "Linear RGB radiance of the active analytic sky background. Returns black outside that background."; }
	auto DMaterialExpressionProceduralSkyRadiance::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionObjectPosition::GetCreationName() const -> std::string_view { return "Object Position"; }
	auto DMaterialExpressionObjectPosition::GetCreationDescription() const -> std::string_view { return "Render primitive bounds center relative to the current view origin (Float3)."; }
	auto DMaterialExpressionObjectPosition::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionVertexNormal::GetCreationName() const -> std::string_view { return "Vertex Normal"; }
	auto DMaterialExpressionVertexNormal::GetCreationDescription() const -> std::string_view { return "Post-vertex-factory world normal for vertex offsets or explicit interpolation."; }
	auto DMaterialExpressionVertexNormal::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionSceneTexture::GetCreationName() const -> std::string_view { return "Scene Texture"; }
	auto DMaterialExpressionSceneTexture::GetCreationDescription() const -> std::string_view { return "PostProcess-only logical scene input. Coordinates are viewport UV."; }
	auto DMaterialExpressionSceneTexture::GetMenuCategory() const -> std::string_view { return "Scene"; }
	auto DMaterialExpressionSceneTexture::GetKeywords() const -> std::string_view { return "scene postprocess"; }

	auto DMaterialExpressionSceneDepth::GetCreationName() const -> std::string_view { return "Scene Depth"; }
	auto DMaterialExpressionSceneDepth::GetCreationDescription() const -> std::string_view { return "Point-sampled device depth, positive view depth and validity (Float3)."; }
	auto DMaterialExpressionSceneDepth::GetMenuCategory() const -> std::string_view { return "Scene"; }
	auto DMaterialExpressionSceneDepth::GetKeywords() const -> std::string_view { return "depth postprocess"; }

	auto DMaterialExpressionScreenPosition::GetCreationName() const -> std::string_view { return "Screen Position"; }
	auto DMaterialExpressionScreenPosition::GetCreationDescription() const -> std::string_view { return "Normalized position within the active pass viewport (Float2)."; }
	auto DMaterialExpressionScreenPosition::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionViewSize::GetCreationName() const -> std::string_view { return "View Size"; }
	auto DMaterialExpressionViewSize::GetCreationDescription() const -> std::string_view { return "Active pass viewport size in pixels (Float2)."; }
	auto DMaterialExpressionViewSize::GetMenuCategory() const -> std::string_view { return "Inputs"; }

	auto DMaterialExpressionTextureCoordinates::GetCreationName() const -> std::string_view { return "Texture Coordinates"; }
	auto DMaterialExpressionTextureCoordinates::GetCreationDescription() const -> std::string_view { return "Reads a mesh UV channel as Float2. Apply transforms with upstream math nodes."; }
	auto DMaterialExpressionTextureCoordinates::GetMenuCategory() const -> std::string_view { return "Inputs"; }
	auto DMaterialExpressionTextureCoordinates::GetKeywords() const -> std::string_view { return "UV Channel UVChannel"; }

	auto DMaterialExpressionTextureParameter::GetCreationName() const -> std::string_view { return "Texture Object Parameter"; }
	auto DMaterialExpressionTextureParameter::GetCreationDescription() const -> std::string_view { return "A texture resource for function inputs or multiple samples. For ordinary texture mapping, use Texture Sample Parameter 2D."; }
	auto DMaterialExpressionTextureParameter::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionTextureSample2D::GetCreationName() const -> std::string_view { return "Texture Sample 2D"; }
	auto DMaterialExpressionTextureSample2D::GetCreationDescription() const -> std::string_view { return "Samples a connected texture resource. For a standalone replaceable texture, use Texture Sample Parameter 2D."; }
	auto DMaterialExpressionTextureSample2D::GetMenuCategory() const -> std::string_view { return "Textures"; }

	auto DMaterialExpressionTextureSampleCube::GetCreationName() const -> std::string_view { return "Texture Sample Cube"; }
	auto DMaterialExpressionTextureSampleCube::GetCreationDescription() const -> std::string_view { return "Samples a connected Cube texture object with a Float3 direction."; }
	auto DMaterialExpressionTextureSampleCube::GetMenuCategory() const -> std::string_view { return "Textures"; }

	auto DMaterialExpressionTextureSampleParameter2D::GetCreationName() const -> std::string_view { return "Texture Sample Parameter 2D"; }
	auto DMaterialExpressionTextureSampleParameter2D::GetCreationDescription() const -> std::string_view { return "Samples a named texture parameter with mesh UV0 or a connected Float2 UV expression. Outputs share one fetch."; }
	auto DMaterialExpressionTextureSampleParameter2D::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionTextureSampleParameterCube::GetCreationName() const -> std::string_view { return "Texture Sample Parameter Cube"; }
	auto DMaterialExpressionTextureSampleParameterCube::GetCreationDescription() const -> std::string_view { return "Samples a named Cube texture with a Float3 direction."; }
	auto DMaterialExpressionTextureSampleParameterCube::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionTransformPosition::GetCreationName() const -> std::string_view { return "Transform Position"; }
	auto DMaterialExpressionTransformPosition::GetCreationDescription() const -> std::string_view { return "Transforms a spatial position between explicit coordinate spaces; World is relative to the current view origin."; }
	auto DMaterialExpressionTransformPosition::GetMenuCategory() const -> std::string_view { return "Transforms"; }

	auto DMaterialExpressionTransformDirection::GetCreationName() const -> std::string_view { return "Transform Direction"; }
	auto DMaterialExpressionTransformDirection::GetCreationDescription() const -> std::string_view { return "Transforms a spatial direction between explicit coordinate spaces."; }
	auto DMaterialExpressionTransformDirection::GetMenuCategory() const -> std::string_view { return "Transforms"; }

	auto DMaterialExpressionTransformNormal::GetCreationName() const -> std::string_view { return "Transform Normal"; }
	auto DMaterialExpressionTransformNormal::GetCreationDescription() const -> std::string_view { return "Transforms and normalizes a spatial normal with inverse-transpose semantics."; }
	auto DMaterialExpressionTransformNormal::GetMenuCategory() const -> std::string_view { return "Transforms"; }

	auto DMaterialExpressionVector4Parameter::GetCreationName() const -> std::string_view { return "Vector Parameter"; }
	auto DMaterialExpressionVector4Parameter::GetCreationDescription() const -> std::string_view { return "Create a new numeric parameter exposed to material instances."; }
	auto DMaterialExpressionVector4Parameter::GetMenuCategory() const -> std::string_view { return "Parameters"; }

	auto DMaterialExpressionVertexInterpolator::GetCreationName() const -> std::string_view { return "Vertex Interpolator"; }
	auto DMaterialExpressionVertexInterpolator::GetCreationDescription() const -> std::string_view { return "Evaluates the input per vertex and interpolates its value to pixel calculations."; }
	auto DMaterialExpressionVertexInterpolator::GetMenuCategory() const -> std::string_view { return "Vertex"; }
}
