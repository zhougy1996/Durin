#include "Shader/Shader.h"
#include "RDG/RDGShaderParameters.h"

#include "RDG/RDGTextureView.h"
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
				"Shader parameter binding '{}' is out of bounds (offset {}, array size {}, struct size {})",
				Binding.Name, Binding.Offset, Binding.ArraySize, Bytes.size());
			for (uint32 Index = 0; Index < Binding.ArraySize; ++Index)
			{
				const auto* Address = Bytes.data() + Binding.Offset + Index * sizeof(Element);
				const auto& Value = *reinterpret_cast<const Element*>(Address);
				FRHIShaderParameterResource Parameter{
					.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex,
					.ArrayElement = Index, .Type = Binding.Type};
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

		auto AppendOrdinaryBinding(const FShaderParameterBinding& Binding,
			std::span<const std::byte> Bytes, std::vector<FRHIShaderParameterResource>& Resources) -> void
		{
			switch (Binding.Type)
			{
			case ERHIBindingType::UniformBuffer:
				requiref(!Binding.bGraphResource, "RDG uniform buffer '{}' requires pass parameters", Binding.Name);
				AppendBindingElements<FRHIUniformBufferRange>(Binding, Bytes, Resources);
				break;
			default:
				AppendBindingElements<FRHIResource*>(Binding, Bytes, Resources);
				break;
			}
		}

		auto GetPassTextureView(FRHICommandListBase& Commands, const FRDGRecordingScope& Scope, FRHITexture* Texture, const FRDGTextureParameter& DeclaredView,
			ERHIBindingType BindingType, std::string_view ShaderName, std::string_view FieldName) -> TRefCountPtr<FRHIView>
		{
			requiref(Texture, "Pass '{}' shader texture '{}' has no backing", Scope.GetPassName(), FieldName);
			auto View = RDGPrivate::GetOrCreateShaderTextureView(Commands, Scope.GetTextureViewCache(DeclaredView.Texture),
				Texture, DeclaredView.Range, BindingType == ERHIBindingType::StorageImage
					? ERHITextureViewUsage::Storage : ERHITextureViewUsage::Sampled);
			checkf(View,
				"Render graph pass '{}' parameter '{}' could not create "
				"an exact view for shader '{}'",
				Scope.GetPassName(), FieldName, ShaderName);
			return View;
		}

		auto AppendRDGShaderBinding(FRHICommandListBase& Commands, const FRDGRecordingScope& Scope, const FRDGParameterLayoutLeaf& Leaf,
			const void* ParameterData, const FShaderParameterBinding& Binding, std::string_view ShaderName,
			std::vector<FRHIShaderParameterResource>& Resources, std::vector<TRefCountPtr<FRHIResource>>& RetainedTextureViews) -> void
		{
			const auto& Member = *Leaf.Metadata;
			const auto* Base = Leaf.GetBase(ParameterData);
			requiref(Base, "Missing RDG uniform buffer for {}", Leaf.Path);
			const void* LeafData = Base + Leaf.Offset;

			for (uint32 ArrayElement = 0; ArrayElement < Binding.ArraySize;
				++ArrayElement)
			{
				const void* ElementData = static_cast<const std::byte*>(LeafData)
					+ static_cast<size_t>(ArrayElement) * Member.ElementSize;
				FRHIShaderParameterResource Parameter{
					.SetIndex = Binding.SetIndex,
					.BindingIndex = Binding.BindingIndex,
					.ArrayElement = ArrayElement,
					.Type = Binding.Type};
				auto ReadWrapper = [&]<typename Wrapper>() -> const Wrapper& {
					const auto& Resource = *static_cast<const Wrapper*>(ElementData);
					requiref(RDGPrivate::HasResource(Resource),
						"Render graph pass '{}' parameter '{}[{}]' is unavailable "
						"for required shader '{}' binding '{}'",
						Scope.GetPassName(), Leaf.Path, ArrayElement, ShaderName, Binding.Name);
					return Resource;
				};
				if (Member.ReadUniform)
				{
					auto* Uniform = RDGPrivate::GetUniformBufferRHI(Member.ReadUniform(ElementData));
					requiref(Uniform && Uniform->GetSize(), "Render graph pass '{}' has no uniform buffer for '{}' in shader '{}'",
						Scope.GetPassName(), Leaf.Path, ShaderName);
					Parameter.Resource = Uniform;
					Parameter.Size = Uniform->GetSize();
				}
				else if (Member.Kind == ERDGParameterMemberKind::TextureSRV || Member.Kind == ERDGParameterMemberKind::TextureUAV)
				{
					const FRDGTextureView* View = Member.Kind == ERDGParameterMemberKind::TextureSRV
						? static_cast<const FRDGTextureView*>(ReadWrapper.template operator()<FRDGTextureSRVRef>())
						: static_cast<const FRDGTextureView*>(ReadWrapper.template operator()<FRDGTextureUAVRef>());
					Parameter.Resource = View->GetRHI();
					requiref(Parameter.Resource, "Render graph pass '{}' has no prepared view for '{}' in shader '{}'",
						Scope.GetPassName(), Leaf.Path, ShaderName);
				}
				else if (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage)
				{
					auto Resolve = [&]<typename Wrapper>() {
						const auto& Field = ReadWrapper.template operator()<Wrapper>();
						return GetPassTextureView(Commands, Scope, Field.Texture->GetRHI(), {Field.Texture, Field.Range},
							Binding.Type, ShaderName, Leaf.Path);
					};
					auto View = Member.Kind == ERDGParameterMemberKind::TextureAccess
						? Resolve.template operator()<FRDGTextureAccess>() : Resolve.template operator()<FRDGTextureParameter>();
					Parameter.Resource = View.GetReference();
					RetainedTextureViews.emplace_back(View.GetReference());
				}
				else
				{
					auto ResolveBuffer = [&]<typename Wrapper>() {
						const auto& GraphBuffer = ReadWrapper.template operator()<Wrapper>();
						if constexpr (std::is_pointer_v<Wrapper>)
						{
							Parameter.Resource = GraphBuffer->GetRHI();
							require(Parameter.Resource);
						}
						else
						{
							const auto& Bytes = [&]() -> const FRDGBufferParameter& {
								if constexpr (std::same_as<Wrapper, FRDGBufferAccess>) return GraphBuffer.Binding;
								else return GraphBuffer;
							}();
							auto* Buffer = Bytes.GetBuffer()->GetRHI();
							const auto Range = Bytes.GetRange();
							require(Buffer && Range.Offset <= UINT32_MAX && Range.Size <= UINT32_MAX);
							auto View = CreateShaderBufferView(Commands, Buffer, Binding.Type, Range.Offset, Range.Size);
							require(View);
							Parameter.Resource = View.GetReference();
							RetainedTextureViews.emplace_back(Parameter.Resource);
						}
					};
					if (Member.Kind == ERDGParameterMemberKind::Buffer)
						ResolveBuffer.template operator()<FRDGBufferParameter>();
					else if (Member.Kind == ERDGParameterMemberKind::BufferSRV)
						ResolveBuffer.template operator()<FRDGBufferSRVRef>();
					else if (Member.Kind == ERDGParameterMemberKind::BufferUAV)
						ResolveBuffer.template operator()<FRDGBufferUAVRef>();
					else ResolveBuffer.template operator()<FRDGBufferAccess>();
				}
				Resources.push_back(Parameter);
			}
		}
	} // namespace

	auto BuildShaderParameterBindings(
		const FShaderParametersMetadata* ParametersMetadata,
		const FShaderReflectionData& Reflection,
		std::vector<FShaderParameterBinding>& OutBindings) -> FShaderOperationResult
	{
		OutBindings.clear();
		auto Map = FShaderParameterMap::FromReflection(Reflection);
		if (!Map) return std::unexpected(Map.error());
		FShaderParameterBindings Bindings;
		auto Result = Bindings.Bind(ParametersMetadata, *Map);
		if (Result) OutBindings.assign(Bindings.GetResources().begin(), Bindings.GetResources().end());
		return Result;
	}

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
		std::span<const FShaderParameterBinding> ParameterBindings,
		const void* ParameterData
	) -> std::vector<FRHIShaderParameterResource>
	{
		checkf(ParameterData != nullptr, "Shader parameter data must not be null");

		size_t DescriptorCount = 0;
		for (const FShaderParameterBinding& Binding : ParameterBindings)
			DescriptorCount += Binding.ArraySize;
		std::vector<FRHIShaderParameterResource> ResourceParameters;
		ResourceParameters.reserve(DescriptorCount);

		const std::span ParameterBytes{static_cast<const std::byte*>(ParameterData), ParametersMetadata.StructSize};
		for (const auto& Binding : ParameterBindings)
			AppendOrdinaryBinding(Binding, ParameterBytes, ResourceParameters);

		return ResourceParameters;
	}

	auto PrepareShaderParametersImpl(FRHIShader* Shader,
		const FShaderParametersMetadata& Metadata,
		std::span<const FShaderParameterBinding> Bindings, const void* Data)
		-> std::shared_ptr<const FRHIShaderParameterBatch>
	{
		return FRHIShaderParameterBatch::Create(Shader, ResolveShaderParameterResources(Metadata, Bindings, Data));
	}

	auto SetShaderParametersImpl(FRHIComputeCommandList& Commands, FRHIShader* Shader,
		const FShaderParametersMetadata& Metadata,
		std::span<const FShaderParameterBinding> Bindings, const void* Data) -> void
	{
		Commands.SetShaderParameters(Shader, ResolveShaderParameterResources(Metadata, Bindings, Data));
	}

	auto RDGPrivate::ClearUnusedGraphResourcesImpl(void* Parameters,
		const FRDGParameterLayout& Layout, std::span<const FShader* const> Shaders) -> void
	{
		if (Shaders.empty() || Layout.ShaderBindings.empty()) return;

		std::vector<bool> RetainedLeaves(Layout.Leaves.size());
		for (const auto* Shader : Shaders)
		{
			if (!Shader) return;
			const auto& Bindings = Shader->GetBindings();
			if (Bindings.GetResources().empty())
			{
				const auto& Stage = Shader->GetShaderMap()->GetResource()->GetStage(Shader->GetResourceIndex());
				if (!Stage->Reflection.ResourceBindings.empty()) return;
			}
			const auto BindingToLeafIndices = Bindings.GetRDGLayoutBindings(Layout);
			if (!BindingToLeafIndices) return;
			for (const uint32 LeafIndex : **BindingToLeafIndices)
				if (LeafIndex != UINT32_MAX) RetainedLeaves[LeafIndex] = true;
		}

		auto* Bytes = static_cast<std::byte*>(Parameters);
		for (const auto& Binding : Layout.ShaderBindings)
		{
			if (RetainedLeaves[Binding.LeafIndex]) continue;
			const auto& Leaf = Layout.Leaves[Binding.LeafIndex];
			if (Leaf.Metadata->ReadUniform || !Leaf.UniformPath.empty()) continue; // Shared uniform buffers are immutable.
			const auto Clear = [&]<typename Resource>() {
				std::fill_n(reinterpret_cast<Resource*>(Bytes + Leaf.Offset), Leaf.Metadata->ArraySize, Resource{});
			};
			switch (Leaf.Metadata->Kind)
			{
			case ERDGParameterMemberKind::Texture: Clear.template operator()<FRDGTextureParameter>(); break;
			case ERDGParameterMemberKind::TextureSRV: Clear.template operator()<FRDGTextureSRVRef>(); break;
			case ERDGParameterMemberKind::TextureUAV: Clear.template operator()<FRDGTextureUAVRef>(); break;
			case ERDGParameterMemberKind::TextureAccess: Clear.template operator()<FRDGTextureAccess>(); break;
			case ERDGParameterMemberKind::BufferSRV: Clear.template operator()<FRDGBufferSRVRef>(); break;
			case ERDGParameterMemberKind::BufferUAV: Clear.template operator()<FRDGBufferUAVRef>(); break;
			case ERDGParameterMemberKind::Buffer: Clear.template operator()<FRDGBufferParameter>(); break;
			case ERDGParameterMemberKind::BufferAccess: Clear.template operator()<FRDGBufferAccess>(); break;
			default: requiref(false, "Invalid graph shader binding '{}'", Binding.Name); break;
			}
		}
	}

	auto SetRDGShaderParametersImpl(
		FRHIComputeCommandList& RHICmdList,
		FRHIShader* RHIShader,
		std::string_view ShaderName,
		EShaderFrequency ShaderFrequency,
		const FShaderParameterBindings& ShaderBindings,
		const FRDGParametersMetadata* GraphMetadata,
		const FShaderParametersMetadata* OrdinaryParametersMetadata,
		const void* ParameterData, const void* DrawParameterData) -> void
	{
		const auto& Scope = FRDGRecordingScope::ForCommandList(RHICmdList);
		const bool bComputeShader = ShaderFrequency == EShaderFrequency::Compute;
		const bool bGraphicsShader = ShaderFrequency == EShaderFrequency::Vertex
			|| ShaderFrequency == EShaderFrequency::Fragment;
		checkf((bComputeShader
			&& Scope.GetPassType() == ERDGPassType::Compute)
			|| (bGraphicsShader
				&& Scope.GetPassType() == ERDGPassType::Graphics),
			"Render graph pass '{}' domain is incompatible with shader '{}' frequency",
			Scope.GetPassName(), ShaderName);
		const auto* Layout = &Scope.GetShaderParameterLayout(ParameterData, GraphMetadata);
		const auto BindingToLeafIndices = ShaderBindings.GetRDGLayoutBindings(*Layout);
		requiref(BindingToLeafIndices.has_value(), "Render graph pass '{}' shader '{}': {}", Scope.GetPassName(), ShaderName,
			BindingToLeafIndices ? std::string{} : BindingToLeafIndices.error());
		const auto ParameterBindings = ShaderBindings.GetResources();

		size_t DescriptorCount = 0, TextureViewCount = 0;
		for (size_t Index = 0; Index < ParameterBindings.size(); ++Index)
		{
			const auto& Binding = ParameterBindings[Index];
			DescriptorCount += Binding.ArraySize;
			if ((**BindingToLeafIndices)[Index] != UINT32_MAX && (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage))
				TextureViewCount += Binding.ArraySize;
		}
		std::vector<FRHIShaderParameterResource> Resources;
		Resources.reserve(DescriptorCount);
		// Views must survive resolution until atomic command publication. The existing
		// immutable RHI batch is a replay owner, not reusable resolution scratch.
		std::vector<TRefCountPtr<FRHIResource>> RetainedTextureViews;
		RetainedTextureViews.reserve(TextureViewCount);
		const auto* OrdinaryBytes = static_cast<const std::byte*>(DrawParameterData ? DrawParameterData : ParameterData);

		for (size_t BindingIndex = 0; BindingIndex < ParameterBindings.size(); ++BindingIndex)
		{
			const auto& Binding = ParameterBindings[BindingIndex];
			const uint32 LeafIndex = (**BindingToLeafIndices)[BindingIndex];
			if (LeafIndex != UINT32_MAX)
			{
				const auto& Leaf = Layout->Leaves[LeafIndex];
				AppendRDGShaderBinding(RHICmdList, Scope, Leaf, ParameterData, Binding, ShaderName, Resources, RetainedTextureViews);
				continue;
			}

			checkf(OrdinaryParametersMetadata != nullptr
				&& OrdinaryBytes != nullptr,
				"Render graph pass '{}' shader '{}' binding '{}' has no composed "
				"graph member or ordinary parameter source",
				Scope.GetPassName(), ShaderName, Binding.Name);
			AppendOrdinaryBinding(Binding, {OrdinaryBytes, OrdinaryParametersMetadata->StructSize}, Resources);
		}

		RHICmdList.SetShaderParameters(RHIShader, Resources);
	}

}
