#include "Shader/Shader.h"
#include "RDG/RDGShaderParameters.h"

#include "RDG/RDGRecordingScope.h"
#include "RHICommandList.h"

namespace Durin
{
	namespace
	{
		template<typename Element>
		auto AppendBindingElements(const FShaderParameterBinding& Binding,
			std::span<const std::byte> Bytes, std::vector<FRHIShaderParameterResource>& Resources) -> void
		{
			checkf(Binding.ArraySize > 0 && Binding.Offset <= Bytes.size()
				&& Binding.ArraySize <= (Bytes.size() - Binding.Offset) / sizeof(Element),
				"Shader set {}, binding {} is out of bounds (offset {}, array size {}, struct size {})",
				Binding.SetIndex, Binding.BindingIndex, Binding.Offset, Binding.ArraySize, Bytes.size());
			for (uint32 Index = 0; Index < Binding.ArraySize; ++Index)
			{
				const auto* Address = Bytes.data() + Binding.Offset + Index * sizeof(Element);
				const auto& Value = *reinterpret_cast<const Element*>(Address);
				FRHIShaderParameterResource Parameter{
					.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex,
					.ArrayElement = Index, .Type = GetBindingType(Binding.Type)};
				if constexpr (std::same_as<Element, FRHIResource*>)
					Parameter.Resource = Value;
				else if constexpr (std::same_as<Element, FRHIUniformBufferRange>)
				{
					Parameter.Resource = Value.Buffer;
					Parameter.Offset = Value.Offset;
					Parameter.Size = Value.Size;
				}
				else if constexpr (std::same_as<Element, FRDGUniformBufferRef>)
				{
					auto* Uniform = Value.GetRHI();
					require(Uniform && Uniform->GetSize());
					Parameter.Resource = Uniform;
					Parameter.Size = Uniform->GetSize();
				}
				else
				{
					requiref(Value, "Shader set {}, binding {}, element {} is unavailable",
						Binding.SetIndex, Binding.BindingIndex, Index);
					Parameter.Resource = Value->GetRHI();
					require(Parameter.Resource);
				}
				Resources.push_back(Parameter);
			}
		}

		auto ResolveBindings(const FShaderParameterBindings& Bindings, std::span<const std::byte> Parameters)
			-> std::vector<FRHIShaderParameterResource>
		{
			std::vector<FRHIShaderParameterResource> Resources;
			Resources.reserve(Bindings.GetDescriptorCount());
			for (const auto& Binding : Bindings.GetEntries())
			{
				using enum EShaderParameterType;
				switch (Binding.Type)
				{
				case UniformBuffer: AppendBindingElements<FRHIUniformBufferRange>(Binding, Parameters, Resources); break;
				case GraphUniformBuffer: AppendBindingElements<FRDGUniformBufferRef>(Binding, Parameters, Resources); break;
				case GraphTexture: AppendBindingElements<FRDGTextureSRVRef>(Binding, Parameters, Resources); break;
				case GraphStorageImage: AppendBindingElements<FRDGTextureUAVRef>(Binding, Parameters, Resources); break;
				case GraphTexelBufferSRV:
				case GraphBufferSRV: AppendBindingElements<FRDGBufferSRVRef>(Binding, Parameters, Resources); break;
				case GraphTexelBufferUAV:
				case GraphBufferUAV: AppendBindingElements<FRDGBufferUAVRef>(Binding, Parameters, Resources); break;
				default: AppendBindingElements<FRHIResource*>(Binding, Parameters, Resources); break;
				}
			}
			return Resources;
		}
	} // namespace

	auto ResolveShaderParameterResources(
		const FShaderParametersMetadata& ParametersMetadata,
		const FShaderParameterBindings& ParameterBindings,
		const void* ParameterData
	) -> std::vector<FRHIShaderParameterResource>
	{
		checkf(ParameterData != nullptr, "Shader parameter data must not be null");
		return ResolveBindings(ParameterBindings,
			{static_cast<const std::byte*>(ParameterData), ParametersMetadata.StructSize});
	}

	auto SetShaderParametersImpl(FRHIComputeCommandList& Commands, FShader& Shader,
		std::span<const std::byte> Parameters) -> void
	{
#if DO_CHECK
		const auto* Type = Shader.GetType();
		check(Type);
		const auto* Metadata = Type->GetParametersMetadata();
		checkf(Metadata && Metadata->StructSize == Parameters.size(),
			"Shader '{}' parameter struct size mismatch or missing metadata", Type->GetName());
		FRDGRecordingScope::ValidateShaderFrequency(Type->GetFrequency());
#endif
		Commands.SetShaderParameters(Shader.GetOrCreateRHIShader(), ResolveBindings(Shader.GetBindings(), Parameters));
	}

	auto RDGPrivate::ClearUnusedGraphResourcesImpl(void* Parameters,
		const FRDGParameterLayout& Layout, std::span<const FShaderParameterBinding> Bindings) -> void
	{
		auto* Bytes = static_cast<std::byte*>(Parameters);
		const auto ClearUnused = [&](std::span<const FRDGParameterField> Fields) {
			auto Binding = Bindings.begin();
			for (const auto& Field : Fields)
			{
				const auto Type = Field.Type;
				if (!IsGraphView(Type)) continue;
				while (Binding != Bindings.end() && Binding->Offset < Field.Offset)
					++Binding;
				if (Binding != Bindings.end() && Binding->Offset == Field.Offset) continue;

				const auto Clear = [&]<typename Resource>() {
					std::fill_n(reinterpret_cast<Resource*>(Bytes + Field.Offset), Field.ArraySize, Resource{});
				};
				switch (Type)
				{
				case EShaderParameterType::GraphTexture: Clear.template operator()<FRDGTextureSRVRef>(); break;
				case EShaderParameterType::GraphStorageImage: Clear.template operator()<FRDGTextureUAVRef>(); break;
				case EShaderParameterType::GraphTexelBufferSRV:
				case EShaderParameterType::GraphBufferSRV: Clear.template operator()<FRDGBufferSRVRef>(); break;
				case EShaderParameterType::GraphTexelBufferUAV:
				case EShaderParameterType::GraphBufferUAV: Clear.template operator()<FRDGBufferUAVRef>(); break;
				default: std::unreachable();
				}
			}
		};
		ClearUnused(Layout.Textures);
		ClearUnused(Layout.Buffers);
	}
}
