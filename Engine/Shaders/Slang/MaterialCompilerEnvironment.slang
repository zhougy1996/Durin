module MaterialCompilerEnvironment;

// Shared dependency root. Registered pass templates supply their own source trees.
import Material.SurfaceMaterial;
import Material.MeshUniforms;
import SceneData;
import ProceduralSky;
import Material.SpecularAntialiasing;
import Lighting.DirectionalShadow;
import Lighting.ViewLightingUniform;
import Lighting.PBRLighting;
import Lighting.SurfaceLighting;

#include "VertexFactory/MaterialVertexEvaluation.slang"
#include "Material/MaterialVertexOutput.slang"
#include "Material/SurfacePasses.slang"

#include "Material/SurfacePassResources.slang"
