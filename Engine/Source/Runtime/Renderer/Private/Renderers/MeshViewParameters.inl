#define MATERIAL_PARAMETER(Name, Type, Binding, Optional) \
	DURIN_STATIC_MATERIAL_PARAMETER(::Durin::FViewUniformShaderParameters, Name, Type, Binding, Optional)
#include "Material/ViewParameters.inl"
#undef MATERIAL_PARAMETER

#define MATERIAL_PARAMETER(Name, Type, Binding, Optional) \
	DURIN_STATIC_MATERIAL_PARAMETER(::Durin::FGPUSceneResourceParameters, Name, Type, Binding, Optional)
#include "Material/GPUSceneParameters.inl"
#undef MATERIAL_PARAMETER
