#include "Shader/Shader.h"
#include "RDG/RDGShaderParameters.h"

#include "RDG/RDGRecordingScope.h"
#include "RHICommandList.h"

namespace Durin
{
	namespace
	{
		auto FlattenShaderParameterMembers(
			const FShaderParametersMetadata* ParametersMetadata,
			std::vector<FShaderParameterMemberMetadata>& OutMembers,
			std::vector<const FShaderParametersMetadata*>& TraversalStack
		) -> void
		{
			if (ParametersMetadata == nullptr)
			{
				return;
			}

			const auto ExistingIt = std::ranges::find(TraversalStack, ParametersMetadata);
			checkf(ExistingIt == TraversalStack.end(), "Shader parameter metadata include cycle detected");
			TraversalStack.push_back(ParametersMetadata);

			FlattenShaderParameterMembers(ParametersMetadata->IncludedParameters, OutMembers, TraversalStack);
			for (const FShaderParameterMemberMetadata& Member : ParametersMetadata->Members)
			{
				if (Member.Name != nullptr && Member.Name[0] != '\0')
				{
					const auto DuplicateIt = std::ranges::find_if(OutMembers, [&Member](const FShaderParameterMemberMetadata& ExistingMember) {
						return ExistingMember.Name != nullptr && std::string_view(ExistingMember.Name) == Member.Name;
					});
					checkf(DuplicateIt == OutMembers.end(), "Duplicate shader parameter member '{}'", Member.Name);
				}

				OutMembers.push_back(Member);
			}

			TraversalStack.pop_back();
		}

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
				if constexpr (std::is_pointer_v<Element>)
					Parameter.Resource = Value;
				else
				{
					Parameter.Resource = Value.Buffer;
					Parameter.Offset = Value.Offset;
					Parameter.Size = Value.Size;
				}
				Resources.push_back(Parameter);
			}
		}

		template<typename Ref>
		void AppendGraphViews(const FShaderParameterBinding& Binding, const std::byte* Pass,
			std::vector<FRHIShaderParameterResource>& Resources)
		{
			require(Pass);
			const auto* Views = reinterpret_cast<const Ref*>(Pass + Binding.Offset);
			for (uint32 Index = 0; Index < Binding.ArraySize; ++Index)
			{
				requiref(Views[Index], "Shader set {}, binding {}, element {} is unavailable",
					Binding.SetIndex, Binding.BindingIndex, Index);
				auto* View = Views[Index]->GetRHI();
				require(View);
				Resources.push_back({.Resource = View, .SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex,
					.ArrayElement = Index, .Type = GetBindingType(Binding.Type)});
			}
		}

		auto ResolveBindings(const FShaderParameterBindings& Bindings, std::span<const std::byte> Ordinary,
			const std::byte* Pass) -> std::vector<FRHIShaderParameterResource>
		{
			std::vector<FRHIShaderParameterResource> Resources;
			Resources.reserve(Bindings.GetDescriptorCount());
			for (const auto& Binding : Bindings.GetResources())
			{
				using enum EShaderParameterType;
				switch (Binding.Type)
				{
				case GraphTexture: AppendGraphViews<FRDGTextureSRVRef>(Binding, Pass, Resources); break;
				case GraphStorageImage: AppendGraphViews<FRDGTextureUAVRef>(Binding, Pass, Resources); break;
				case GraphTexelBufferSRV:
				case GraphBufferSRV: AppendGraphViews<FRDGBufferSRVRef>(Binding, Pass, Resources); break;
				case GraphTexelBufferUAV:
				case GraphBufferUAV: AppendGraphViews<FRDGBufferUAVRef>(Binding, Pass, Resources); break;
				default: AppendBindingElements<FRHIResource*>(Binding, Ordinary, Resources); break;
				}
			}
			for (const auto& Binding : Bindings.GetUniformBuffers())
				AppendBindingElements<FRHIUniformBufferRange>(Binding, Ordinary, Resources);
			for (const auto& Binding : Bindings.GetGraphUniformBuffers())
			{
				require(Pass);
				auto* Uniform = reinterpret_cast<const FRDGUniformBufferRef*>(Pass + Binding.Offset)->GetRHI();
				require(Uniform && Uniform->GetSize());
				Resources.push_back({.Resource = Uniform, .SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex,
					.Type = ERHIBindingType::UniformBuffer, .Size = Uniform->GetSize()});
			}
			return Resources;
		}
	} // namespace

	auto BuildCombinedShaderParametersMetadataStorage(
		std::string_view StructName,
		uint32 StructSize,
		uint32 StructAlignment,
		std::span<const FShaderParameterMemberMetadata> OwnMembers,
		const FShaderParametersMetadata* IncludedParameters
	) -> FShaderParametersMetadataStorage
	{
		FShaderParametersMetadataStorage Storage;
		Storage.OwnedMembers.reserve(OwnMembers.size() + (IncludedParameters ? IncludedParameters->Members.size() : 0));

		std::vector<const FShaderParametersMetadata*> TraversalStack;
		FlattenShaderParameterMembers(IncludedParameters, Storage.OwnedMembers, TraversalStack);
		for (const FShaderParameterMemberMetadata& Member : OwnMembers)
		{
			if (Member.Name != nullptr && Member.Name[0] != '\0')
			{
				const auto DuplicateIt = std::ranges::find_if(Storage.OwnedMembers, [&Member](const FShaderParameterMemberMetadata& ExistingMember) {
					return ExistingMember.Name != nullptr && std::string_view(ExistingMember.Name) == Member.Name;
				});
				checkf(DuplicateIt == Storage.OwnedMembers.end(), "Duplicate shader parameter member '{}'", Member.Name);
			}

			Storage.OwnedMembers.push_back(Member);
		}

		Storage.Metadata.StructName = StructName.data();
		Storage.Metadata.StructSize = StructSize;
		Storage.Metadata.StructAlignment = StructAlignment;
		// OwnedMembers already contains the complete inherited layout.
		Storage.Metadata.IncludedParameters = nullptr;
		Storage.Metadata.Members = Storage.OwnedMembers;
		return Storage;
	}

	auto ResolveShaderParameterResources(
		const FShaderParametersMetadata& ParametersMetadata,
		const FShaderParameterBindings& ParameterBindings,
		const void* ParameterData
	) -> std::vector<FRHIShaderParameterResource>
	{
		checkf(ParameterData != nullptr, "Shader parameter data must not be null");
		return ResolveBindings(ParameterBindings,
			{static_cast<const std::byte*>(ParameterData), ParametersMetadata.StructSize}, nullptr);
	}

	auto SetShaderParametersImpl(FRHIComputeCommandList& Commands, FRHIShader* Shader,
		const FShaderParametersMetadata& Metadata,
		const FShaderParameterBindings& Bindings, const void* Data) -> void
	{
		Commands.SetShaderParameters(Shader, ResolveShaderParameterResources(Metadata, Bindings, Data));
	}

	auto RDGPrivate::ClearUnusedGraphResourcesImpl(void* Parameters,
		const FRDGParameterLayout& Layout, std::span<const FShaderParameterBinding> Bindings) -> void
	{
		auto* Bytes = static_cast<std::byte*>(Parameters);
		const auto ClearUnused = [&](std::span<const FRDGParameterField> Fields) {
			auto Binding = Bindings.begin();
			for (const auto& Field : Fields)
			{
				if (!IsRDGShaderView(Field.Member->Kind)) continue;
				while (Binding != Bindings.end() && Binding->Offset < Field.Offset)
					++Binding;
				if (Binding != Bindings.end() && Binding->Offset == Field.Offset) continue;

				const auto Clear = [&]<typename Resource>() {
					std::fill_n(reinterpret_cast<Resource*>(Bytes + Field.Offset), Field.Member->ArraySize, Resource{});
				};
				switch (Field.Member->Kind)
				{
				case ERDGParameterMemberKind::TextureSRV: Clear.template operator()<FRDGTextureSRVRef>(); break;
				case ERDGParameterMemberKind::TextureUAV: Clear.template operator()<FRDGTextureUAVRef>(); break;
				case ERDGParameterMemberKind::BufferSRV: Clear.template operator()<FRDGBufferSRVRef>(); break;
				case ERDGParameterMemberKind::BufferUAV: Clear.template operator()<FRDGBufferUAVRef>(); break;
				default: requiref(false, "Invalid graph shader binding '{}'", Field.Member->Name); break;
				}
			}
		};
		ClearUnused(Layout.Textures);
		ClearUnused(Layout.Buffers);
	}

	auto RDGPrivate::SetShaderParametersImpl(FRHIComputeCommandList& RHICmdList, FShader& Shader,
		const FRDGParametersMetadata* GraphMetadata, const void* ParameterData, const void* DrawParameterData) -> void
	{
		const auto ShaderFrequency = Shader.GetType()->GetFrequency();
		const auto& Scope = FRDGRecordingScope::ForCommandList(RHICmdList);
		const bool bComputeShader = ShaderFrequency == EShaderFrequency::Compute;
		const bool bGraphicsShader = ShaderFrequency == EShaderFrequency::Vertex
			|| ShaderFrequency == EShaderFrequency::Fragment;
		checkf((bComputeShader
			&& Scope.GetAccessDomain() == ERDGAccessDomain::Compute)
			|| (bGraphicsShader
				&& Scope.GetAccessDomain() == ERDGAccessDomain::Graphics),
			"Render graph pass '{}' domain is incompatible with shader '{}' frequency",
			Scope.GetPassName(), Shader.GetType()->GetName());
		Scope.ValidateShaderParameters(ParameterData, GraphMetadata);
		const auto* Pass = static_cast<const std::byte*>(ParameterData);
		const auto* Ordinary = static_cast<const std::byte*>(DrawParameterData);
		RHICmdList.SetShaderParameters(Shader.GetOrCreateRHIShader(), ResolveBindings(Shader.GetBindings(),
			{Ordinary, GraphMetadata->StructSize}, Pass));
	}

}
