#include "Shader/Shader.h"

#include "RDG/RDGTextureView.h"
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
			case ERHIBindingType::UniformBufferDynamic:
				AppendBindingElements<FRHIUniformBufferRange>(Binding, Bytes, Resources);
				break;
			case ERHIBindingType::StorageBuffer:
				AppendBindingElements<FRHIStorageBufferRange>(Binding, Bytes, Resources);
				break;
			default:
				AppendBindingElements<FRHIResource*>(Binding, Bytes, Resources);
				break;
			}
		}

		auto GetPassTextureView(const FRDGParameterResolver& Resolver, FRHITexture* Texture, const FRDGTextureParameter& DeclaredView,
			ERHIBindingType BindingType, std::string_view ShaderName, std::string_view FieldName) -> FTextureViewRHIRef
		{
			requiref(Texture, "Pass '{}' shader texture '{}' has no backing", Resolver.GetPassName(), FieldName);
			auto View = RDGPrivate::GetOrCreateShaderTextureView(Resolver.GetTextureViewCache(DeclaredView.Texture),
				Texture, DeclaredView.Range, BindingType == ERHIBindingType::StorageImage
					? ERHITextureViewUsage::Storage : ERHITextureViewUsage::Sampled);
			checkf(View,
				"Render graph pass '{}' parameter '{}' could not create "
				"an exact view for shader '{}'",
				Resolver.GetPassName(), FieldName, ShaderName);
			return View;
		}

		auto AppendRDGShaderBinding(const FRDGParameterResolver& Resolver, const FRDGParameterLayoutLeaf& Leaf,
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
						Resolver.GetPassName(), Leaf.Path, ArrayElement, ShaderName, Binding.Name);
					return Resource;
				};
				if (Member.Kind == ERDGParameterMemberKind::TextureSRV || Member.Kind == ERDGParameterMemberKind::TextureUAV)
				{
					const FRDGTextureView* View = Member.Kind == ERDGParameterMemberKind::TextureSRV
						? static_cast<const FRDGTextureView*>(ReadWrapper.template operator()<FRDGTextureSRVRef>())
						: static_cast<const FRDGTextureView*>(ReadWrapper.template operator()<FRDGTextureUAVRef>());
					Parameter.Resource = View->GetRHI();
					requiref(Parameter.Resource, "Render graph pass '{}' has no prepared view for '{}' in shader '{}'",
						Resolver.GetPassName(), Leaf.Path, ShaderName);
				}
				else if (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage)
				{
					auto Resolve = [&]<typename Wrapper>() {
						const auto& Field = ReadWrapper.template operator()<Wrapper>();
						return GetPassTextureView(Resolver, Resolver.GetTexture(Field), {Field.Texture, Field.Range},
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
						Parameter.Resource = Resolver.GetBuffer(GraphBuffer);
						const auto& Range = [&]() -> decltype(auto) {
							if constexpr (std::is_pointer_v<Wrapper>) return *GraphBuffer;
							else return (GraphBuffer);
						}();
						Parameter.Offset = static_cast<uint32>(Range.Offset);
						Parameter.Size = static_cast<uint32>(Range.Size);
						checkf(Parameter.Offset == Range.Offset && Parameter.Size == Range.Size,
							"Render graph pass '{}' parameter '{}' buffer range exceeds "
							"shader submission limits", Resolver.GetPassName(), Leaf.Path);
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

	auto SetShaderParametersImpl(FRHICommandListBase& Commands, FRHIShader* Shader,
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
			if (Bindings.GetResources().empty() && !Shader->GetReflection().ResourceBindings.empty()) return;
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
			if (!Leaf.UniformPath.empty()) continue; // Shared uniform buffers are immutable.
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

	auto SetPassShaderParametersImpl(FRHICommandListBase& Commands, FRHIShader* Shader, std::string_view ShaderName, EShaderFrequency Frequency,
		std::span<const FShaderParameterBinding> Bindings, std::span<const std::byte> Data) -> void
	{
		std::vector<FRHIShaderParameterResource> Resources;
		std::vector<FTextureViewRHIRef> Views;
		const bool bCompute = Frequency == EShaderFrequency::Compute;
		const auto ReadAccess = bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
		const auto* Pass = FRDGParameterResolver::FindForCommandList(Commands);
		requiref(!Pass || Pass->GetPassType() == (bCompute ? ERDGPassType::Compute : ERDGPassType::Graphics),
			"Pass domain is incompatible with shader '{}'", ShaderName);
		for (const auto& Binding : Bindings)
		{
			if (!Binding.bGraphResource)
			{
				AppendOrdinaryBinding(Binding, Data, Resources);
				continue;
			}
			require(Binding.ArraySize == 1 && Binding.Offset < Data.size());
			const auto* Address = Data.data() + Binding.Offset;
			FRHIShaderParameterResource Resource{.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex, .Type = Binding.Type};
			if (Binding.Type == ERHIBindingType::StorageBuffer)
			{
				require(sizeof(const FRDGBufferAccess*) <= Data.size() - Binding.Offset);
				const auto* Field = *reinterpret_cast<const FRDGBufferAccess* const*>(Address);
				require(Pass && Field);
				Resource.Resource = Pass->GetBuffer(*Field);
				requiref(Field->Access == ReadAccess && Field->Use == ERDGUse::Read,
					"Pass buffer access is incompatible with shader binding '{}'", Binding.Name);
				require(Field->Offset <= UINT32_MAX && Field->Size <= UINT32_MAX);
				Resource.Offset = static_cast<uint32>(Field->Offset);
				Resource.Size = static_cast<uint32>(Field->Size);
			}
			else
			{
				require((Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage)
					&& sizeof(FPassShaderTexture) <= Data.size() - Binding.Offset);
				const auto& Input = *reinterpret_cast<const FPassShaderTexture*>(Address);
				requiref(Pass ? Input.Field && !Input.External : !Input.Field,
					"Shader '{}' binding '{}' requires a field declared by the executing pass", ShaderName, Binding.Name);
				Resource.Resource = Input.External;
				if (Pass)
				{
					const auto Access = Binding.Type == ERHIBindingType::StorageImage ? ERHIAccess::ComputeShaderReadWrite : ReadAccess;
					auto* Texture = Pass->GetShaderTexture(*Input.Field, Access);
					Views.push_back(GetPassTextureView(*Pass, Texture, *Input.Field, Binding.Type, ShaderName, Binding.Name));
					Resource.Resource = Views.back().GetReference();
				}
			}
			requiref(Resource.Resource, "Missing required shader parameter '{}'", Binding.Name);
			Resources.push_back(Resource);
		}
		Commands.SetShaderParameters(Shader, Resources);
	}

	auto SetRDGShaderParametersImpl(
		FRHICommandListBase& RHICmdList,
		FRHIShader* RHIShader,
		std::string_view ShaderName,
		EShaderFrequency ShaderFrequency,
		const FShaderParameterBindings& ShaderBindings,
		const FRDGParametersMetadata* GraphMetadata,
		const FShaderParametersMetadata* OrdinaryParametersMetadata,
		const void* ParameterData) -> void
	{
		const auto& Resolver = FRDGParameterResolver::ForCommandList(RHICmdList);
		const bool bComputeShader = ShaderFrequency == EShaderFrequency::Compute;
		const bool bGraphicsShader = ShaderFrequency == EShaderFrequency::Vertex
			|| ShaderFrequency == EShaderFrequency::Fragment;
		checkf((bComputeShader
			&& Resolver.GetPassType() == ERDGPassType::Compute)
			|| (bGraphicsShader
				&& Resolver.GetPassType() == ERDGPassType::Graphics),
			"Render graph pass '{}' domain is incompatible with shader '{}' frequency",
			Resolver.GetPassName(), ShaderName);
		const auto* Layout = &Resolver.GetShaderParameterLayout(ParameterData, GraphMetadata);
		const auto BindingToLeafIndices = ShaderBindings.GetRDGLayoutBindings(*Layout);
		requiref(BindingToLeafIndices.has_value(), "Render graph pass '{}' shader '{}': {}", Resolver.GetPassName(), ShaderName,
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
		const auto* OrdinaryBytes = static_cast<const std::byte*>(
			ParameterData);

		for (size_t BindingIndex = 0; BindingIndex < ParameterBindings.size(); ++BindingIndex)
		{
			const auto& Binding = ParameterBindings[BindingIndex];
			const uint32 LeafIndex = (**BindingToLeafIndices)[BindingIndex];
			if (LeafIndex != UINT32_MAX)
			{
				const auto& Leaf = Layout->Leaves[LeafIndex];
				AppendRDGShaderBinding(Resolver, Leaf, ParameterData, Binding, ShaderName, Resources, RetainedTextureViews);
				continue;
			}

			checkf(OrdinaryParametersMetadata != nullptr
				&& OrdinaryBytes != nullptr,
				"Render graph pass '{}' shader '{}' binding '{}' has no composed "
				"graph member or ordinary parameter source",
				Resolver.GetPassName(), ShaderName, Binding.Name);
			AppendOrdinaryBinding(Binding, {OrdinaryBytes, OrdinaryParametersMetadata->StructSize}, Resources);
		}

		RHICmdList.SetShaderParameters(RHIShader, Resources);
	}

}
