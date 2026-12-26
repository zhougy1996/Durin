#include "AssetForge/Builtins/PBRMaterialParameters.h"

namespace Durin::AssetForge::Builtins
{
	namespace MaterialParameters
	{
		auto BaseColorName() -> const FName&
		{
			static const FName Name("BaseColor");
			return Name;
		}

		auto BaseColorTextureName() -> const FName&
		{
			static const FName Name("BaseColorTexture");
			return Name;
		}

		auto OpacityName() -> const FName&
		{
			static const FName Name("Opacity");
			return Name;
		}

#define DURIN_DEFINE_MATERIAL_PARAMETER_NAME(FunctionName, Literal) \
		auto FunctionName() -> const FName& { static const FName Name(Literal); return Name; }
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(NormalName, "Normal")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(NormalTextureName, "NormalTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(MetallicName, "Metallic")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(MetallicTextureName, "MetallicTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(RoughnessName, "Roughness")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(RoughnessTextureName, "RoughnessTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(AmbientOcclusionName, "AmbientOcclusion")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(AmbientOcclusionTextureName, "AmbientOcclusionTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(EmissiveName, "Emissive")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(EmissiveTextureName, "EmissiveTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(OpacityTextureName, "OpacityTexture")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(OpacityMaskName, "OpacityMask")
		DURIN_DEFINE_MATERIAL_PARAMETER_NAME(OpacityMaskTextureName, "OpacityMaskTexture")
#undef DURIN_DEFINE_MATERIAL_PARAMETER_NAME

		auto GetPBRParameterId(FName Name) -> FGuid
		{
			// Serialized by existing materials and instances. Never regenerate these IDs.
			static const std::unordered_map<FName, FGuid> Ids{
				{"BaseColor", {0x6c4d841a,0x88e14c35,0xa428910e,0xa8338339}},
				{"BaseColorTexture", {0xe0588f9f,0x2cb64c17,0x9e4823fd,0xbc71e936}},
				{"BaseColorUVChannel", {0x672ac603,0xe3b849d3,0xa0bd40a7,0x808f40d9}},
				{"BaseColorUVScale", {0xefb7f324,0x0be949d7,0xb5e2aaf5,0xfb4e6805}},
				{"BaseColorUVOffset", {0x7f06899b,0x33f5416d,0x9d07e4b0,0x86d9f512}},
				{"BaseColorUVRotation", {0x35f1f695,0xc8bb4c59,0x89f55c74,0x8e297b22}},
				{"Normal", {0xa21d2ef5,0x01bc40af,0x8912265f,0x401a1013}},
				{"NormalTexture", {0x5555fb8e,0xc41041d9,0xb9090b80,0x60e5897d}},
				{"NormalUVChannel", {0x5bd333c3,0x4f7b4794,0x8719fbbc,0xf6c55aa5}},
				{"NormalUVScale", {0xa5a9c83b,0x4eb44263,0x83a69589,0xbc5c51fa}},
				{"NormalUVOffset", {0xd8f1ff6d,0x0da845d3,0xb263bf33,0x6b268992}},
				{"NormalUVRotation", {0xef2664e3,0xf45b4f20,0xaad6baa4,0x6486f63f}},
				{"Metallic", {0x86355aae,0x5820462d,0xbc3690b8,0x402a06d4}},
				{"MetallicTexture", {0xef53c105,0x25e141e2,0x97cc521f,0xffaa7c62}},
				{"MetallicUVChannel", {0x4555094e,0x5e2146f8,0x8fa5461c,0x2855e779}},
				{"MetallicUVScale", {0xd24b6330,0xa6b94232,0xb929e02e,0xee5eb8cb}},
				{"MetallicUVOffset", {0x823917fc,0x577e4492,0xaee15bf5,0x1f7f99c9}},
				{"MetallicUVRotation", {0x3c598714,0x16174535,0x936eb4db,0xe5a210cd}},
				{"Roughness", {0xec8d8285,0xab4549b3,0xaf1321be,0xcd490348}},
				{"RoughnessTexture", {0xb2a36b19,0xefbd433d,0xa4ff5687,0x02ebc864}},
				{"RoughnessUVChannel", {0x5f31c554,0x120d438c,0xac871567,0xea3dfb2c}},
				{"RoughnessUVScale", {0x52b3dde0,0x3355417b,0xbf05eb11,0xa4d57d74}},
				{"RoughnessUVOffset", {0xe8c9892e,0xfe2c471b,0xb76eeef3,0xd38a0eab}},
				{"RoughnessUVRotation", {0x682ca789,0x18bd4ec4,0xa00f271a,0xd7527e59}},
				{"AmbientOcclusion", {0x4ff53bc5,0x0c1c47a8,0x8453e4b2,0xa6be893c}},
				{"AmbientOcclusionTexture", {0x88e38c97,0x44ac4b15,0xa203c18f,0x4e2b7d6e}},
				{"AmbientOcclusionUVChannel", {0x22268e45,0x22ea4186,0x8c8032ae,0xbf3563a6}},
				{"AmbientOcclusionUVScale", {0x8cd74420,0x60764ea4,0x88fb76ac,0xc08804d4}},
				{"AmbientOcclusionUVOffset", {0xfcc40232,0xb6604de4,0x95123d02,0xe05dde5e}},
				{"AmbientOcclusionUVRotation", {0x82b3fdc3,0x0f8840ad,0xbe12abdb,0xbc5732b1}},
				{"Emissive", {0x0f059660,0xe75b4f74,0x934095ee,0x0dad4764}},
				{"EmissiveTexture", {0xe544e53b,0x699b4f83,0x8f0b29f7,0x18aa9d02}},
				{"EmissiveUVChannel", {0xe3da1eb1,0xb9374251,0xb671d414,0x3589b22a}},
				{"EmissiveUVScale", {0xb9e82178,0x3fcd43e7,0x94aa7826,0x15b81866}},
				{"EmissiveUVOffset", {0x165e8be8,0x46a44106,0xb22d3a0f,0x25bd23cb}},
				{"EmissiveUVRotation", {0x76c5afe3,0xd08148cb,0x86c9125d,0x8accbce1}},
				{"Opacity", {0x76c3ab5f,0x5de94104,0xaa6d0fb6,0xb44ab8a1}},
				{"OpacityTexture", {0xd6e3072e,0xc97146de,0xb699855e,0x6f96c767}},
				{"OpacityUVChannel", {0x9390003c,0x799e47e6,0x8aa7085f,0x02682928}},
				{"OpacityUVScale", {0x15e6d53d,0x890241ca,0x915eb4d1,0x32b0caa0}},
				{"OpacityUVOffset", {0xad888dbb,0x10934047,0x82901991,0x3f0ea763}},
				{"OpacityUVRotation", {0x5751ef57,0xf71d45e4,0x906ce613,0x9d22b2c4}},
				{"OpacityMask", {0x6cd33852,0x373a4803,0xb2847fd3,0x319add4d}},
				{"OpacityMaskTexture", {0xc4b39494,0xac194da8,0xb9b9beef,0x69c94797}},
				{"OpacityMaskUVChannel", {0xfe9b13ed,0x48be4534,0xae1d9f02,0x4e56aed0}},
				{"OpacityMaskUVScale", {0x89485eda,0xbf1d448a,0x8142d9b3,0xcc7705d1}},
				{"OpacityMaskUVOffset", {0xefb2320e,0x8b514460,0xb3e92d3a,0x973d358a}},
				{"OpacityMaskUVRotation", {0x4a40ca6b,0xa7fe48ae,0xb2af647a,0x7027f949}},
			};
			const auto It = Ids.find(Name);
			return It == Ids.end() ? FGuid{} : It->second;
		}
	}
}
