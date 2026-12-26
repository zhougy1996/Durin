#include "VulkanPipeline.h"

#include "Backend/RHICreation.h"

#include "Profiling/Profiling.h"

#include "RHICommandList.h"
#include "VulkanBuffer.h"
#include "VulkanCommandBuffer.h"
#include "VulkanContext.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanRHIPrivate.h"
#include "VulkanRenderPass.h"
#include "VulkanShader.h"
#include "VulkanTexture.h"
#include "VulkanDescriptorSets.h"

namespace Durin::VulkanRHI
{

	static auto AppendShaderStageCreateInfo(std::vector<vk::PipelineShaderStageCreateInfo>& ShaderStages, vk::ShaderStageFlagBits ShaderStage, const FRHIShader* ShaderRHI) -> void
	{
		if (ShaderRHI)
		{
			const FVulkanShader* VulkanShader = static_cast<const FVulkanShader*>(ShaderRHI);
			vk::PipelineShaderStageCreateInfo ShaderStageInfo;
			ShaderStageInfo
				.setStage(ShaderStage)
				.setModule(VulkanShader->GetShaderModule())
				.setPName(VulkanShader->GetEntryPoint());

			ShaderStages.push_back(ShaderStageInfo);
		}
	}

	static std::vector<vk::PipelineShaderStageCreateInfo> MakeShaderStageCreateInfos(const FBoundShaders& BoundShaders)
	{
		std::vector<vk::PipelineShaderStageCreateInfo> ShaderStages;

		AppendShaderStageCreateInfo(ShaderStages, vk::ShaderStageFlagBits::eVertex, BoundShaders.VertexShader);
		AppendShaderStageCreateInfo(ShaderStages, vk::ShaderStageFlagBits::eFragment, BoundShaders.FragmentShader);

		return ShaderStages;
	}

	// Table/result keys retain shared descriptions, charged once by RHI.
	template<typename T> static auto PipelineMetadataBytes(const T& Key) -> uint64
	{
		const uint64 Bytes = GetPipelineKeyOwnedBytes(Key) + 1024;
		if constexpr (std::same_as<T, FGraphicsPipelineStateKey>)
			return Bytes * 2 + sizeof(FVulkanGraphicsPipelineState); // Object and live index. The LRU holds no key.
		return Bytes * 2 + 2 * sizeof(void*);
	}

	static auto ToVulkan_PrimitiveTopology(FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology) -> vk::PrimitiveTopology
	{
		switch (Topology)
		{
		case FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList:
			return vk::PrimitiveTopology::eTriangleList;
		case FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList:
			return vk::PrimitiveTopology::eLineList;
		default:
			return vk::PrimitiveTopology::eTriangleList;
		}
	}

	static auto ToVulkan_PolygonMode(ERHIPolygonMode Mode) -> vk::PolygonMode
	{
		return Mode == ERHIPolygonMode::Line ? vk::PolygonMode::eLine : vk::PolygonMode::eFill;
	}

	static auto ToVulkan_CullMode(ERHICullMode Mode) -> vk::CullModeFlags
	{
		switch (Mode)
		{
		case ERHICullMode::None: return vk::CullModeFlagBits::eNone;
		case ERHICullMode::Front: return vk::CullModeFlagBits::eFront;
		case ERHICullMode::Back: return vk::CullModeFlagBits::eBack;
		default: return vk::CullModeFlagBits::eNone;
		}
	}

	static auto ToVulkan_FrontFace(ERHIFrontFace FrontFace) -> vk::FrontFace
	{
		return FrontFace == ERHIFrontFace::CounterClockwise
			? vk::FrontFace::eCounterClockwise : vk::FrontFace::eClockwise;
	}

	static auto ToVulkan_DepthCompareOp(ERHIDepthCompareOp CompareOp) -> vk::CompareOp
	{
		switch (CompareOp)
		{
		case ERHIDepthCompareOp::Never: return vk::CompareOp::eNever;
		case ERHIDepthCompareOp::Less: return vk::CompareOp::eLess;
		case ERHIDepthCompareOp::Equal: return vk::CompareOp::eEqual;
		case ERHIDepthCompareOp::LessOrEqual: return vk::CompareOp::eLessOrEqual;
		case ERHIDepthCompareOp::Greater: return vk::CompareOp::eGreater;
		case ERHIDepthCompareOp::NotEqual: return vk::CompareOp::eNotEqual;
		case ERHIDepthCompareOp::GreaterOrEqual: return vk::CompareOp::eGreaterOrEqual;
		case ERHIDepthCompareOp::Always: return vk::CompareOp::eAlways;
		default: return vk::CompareOp::eNever;
		}
	}

	static auto ToVulkan_StencilOp(ERHIStencilOp Op) -> vk::StencilOp
	{
		switch (Op)
		{
		case ERHIStencilOp::Keep: return vk::StencilOp::eKeep;
		case ERHIStencilOp::Zero: return vk::StencilOp::eZero;
		case ERHIStencilOp::Replace: return vk::StencilOp::eReplace;
		case ERHIStencilOp::IncrementClamp: return vk::StencilOp::eIncrementAndClamp;
		case ERHIStencilOp::DecrementClamp: return vk::StencilOp::eDecrementAndClamp;
		case ERHIStencilOp::Invert: return vk::StencilOp::eInvert;
		case ERHIStencilOp::IncrementWrap: return vk::StencilOp::eIncrementAndWrap;
		case ERHIStencilOp::DecrementWrap: return vk::StencilOp::eDecrementAndWrap;
		default: return vk::StencilOp::eKeep;
		}
	}

	static auto ToVulkan_StencilFace(const FRHIStencilFaceState& Face,
		const FDepthStencilStateInitializerRHI& State) -> vk::StencilOpState
	{
		return vk::StencilOpState{}
			.setFailOp(ToVulkan_StencilOp(Face.FailOp))
			.setPassOp(ToVulkan_StencilOp(Face.PassOp))
			.setDepthFailOp(ToVulkan_StencilOp(Face.DepthFailOp))
			.setCompareOp(ToVulkan_DepthCompareOp(Face.CompareOp))
			.setCompareMask(State.StencilCompareMask)
			.setWriteMask(State.StencilWriteMask)
			.setReference(State.StencilReference);
	}

	static auto ToVulkan_BlendFactor(ERHIBlendFactor Factor) -> vk::BlendFactor
	{
		switch (Factor)
		{
		case ERHIBlendFactor::Zero: return vk::BlendFactor::eZero;
		case ERHIBlendFactor::One: return vk::BlendFactor::eOne;
		case ERHIBlendFactor::SrcColor: return vk::BlendFactor::eSrcColor;
		case ERHIBlendFactor::OneMinusSrcColor: return vk::BlendFactor::eOneMinusSrcColor;
		case ERHIBlendFactor::DstColor: return vk::BlendFactor::eDstColor;
		case ERHIBlendFactor::OneMinusDstColor: return vk::BlendFactor::eOneMinusDstColor;
		case ERHIBlendFactor::SrcAlpha: return vk::BlendFactor::eSrcAlpha;
		case ERHIBlendFactor::OneMinusSrcAlpha:
			return vk::BlendFactor::eOneMinusSrcAlpha;
		case ERHIBlendFactor::DstAlpha: return vk::BlendFactor::eDstAlpha;
		case ERHIBlendFactor::OneMinusDstAlpha: return vk::BlendFactor::eOneMinusDstAlpha;
		case ERHIBlendFactor::ConstantColor: return vk::BlendFactor::eConstantColor;
		case ERHIBlendFactor::OneMinusConstantColor: return vk::BlendFactor::eOneMinusConstantColor;
		case ERHIBlendFactor::ConstantAlpha: return vk::BlendFactor::eConstantAlpha;
		case ERHIBlendFactor::OneMinusConstantAlpha: return vk::BlendFactor::eOneMinusConstantAlpha;
		case ERHIBlendFactor::SrcAlphaSaturate: return vk::BlendFactor::eSrcAlphaSaturate;
		default: return vk::BlendFactor::eZero;
		}
	}

	static auto ToVulkan_BlendOp(ERHIBlendOp BlendOp) -> vk::BlendOp
	{
		switch (BlendOp)
		{
		case ERHIBlendOp::Add: return vk::BlendOp::eAdd;
		case ERHIBlendOp::Subtract: return vk::BlendOp::eSubtract;
		case ERHIBlendOp::ReverseSubtract: return vk::BlendOp::eReverseSubtract;
		case ERHIBlendOp::Min: return vk::BlendOp::eMin;
		case ERHIBlendOp::Max: return vk::BlendOp::eMax;
		default: return vk::BlendOp::eAdd;
		}
	}

	static auto ToVulkan_ColorWriteMask(ERHIColorWriteMask Mask)
		-> vk::ColorComponentFlags
	{
		vk::ColorComponentFlags Result;
		if (EnumHasAnyFlags(Mask, ERHIColorWriteMask::Red))
			Result |= vk::ColorComponentFlagBits::eR;
		if (EnumHasAnyFlags(Mask, ERHIColorWriteMask::Green))
			Result |= vk::ColorComponentFlagBits::eG;
		if (EnumHasAnyFlags(Mask, ERHIColorWriteMask::Blue))
			Result |= vk::ColorComponentFlagBits::eB;
		if (EnumHasAnyFlags(Mask, ERHIColorWriteMask::Alpha))
			Result |= vk::ColorComponentFlagBits::eA;
		return Result;
	}

	static auto ToVulkan_SampleCount(uint8 NumSamples) -> vk::SampleCountFlagBits
	{
		switch (NumSamples)
		{
		case 1: return vk::SampleCountFlagBits::e1;
		case 2: return vk::SampleCountFlagBits::e2;
		case 4: return vk::SampleCountFlagBits::e4;
		case 8: return vk::SampleCountFlagBits::e8;
		case 16: return vk::SampleCountFlagBits::e16;
		default: checkf(false, "Unsupported graphics pipeline sample count: {}", NumSamples); return vk::SampleCountFlagBits::e1;
		}
	}

	// The registry survives manager teardown until deferred RHI destruction.
	// Its lock excludes the base destructor. A zero refcount is never revived.
	struct FVulkanGraphicsIndex
	{
		std::mutex Mutex;
		std::unordered_map<FGraphicsPipelineStateKey, FVulkanGraphicsPipelineState*, FGraphicsPipelineStateKeyHasher> Objects;

		auto Find(const FGraphicsPipelineStateKey& Key) -> TRefCountPtr<FVulkanGraphicsPipelineState>
		{
			std::lock_guard Lock(Mutex);
			const auto It = Objects.find(Key);
			if (It == Objects.end() || !It->second->TryAddRef()) return {};
			return {It->second, false};
		}
	};

	void FVulkanGraphicsPipelineState::DeleteVkPipeline()
	{
		if (Pipeline)
			Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::Pipeline,
				std::exchange(Pipeline, vk::Pipeline{}));
	}

	FVulkanGraphicsPipelineState::FVulkanGraphicsPipelineState(FVulkanDevice& InDevice,
		const FVulkanGraphicsPipelineInputs& InInputs, FGraphicsPipelineStateKey InKey,
		const FVulkanLayout& InLayout, std::shared_ptr<FVulkanGraphicsIndex> InIndex)
		: FRHIGraphicsPipelineState(InInputs.Initializer.BoundShaders.VertexShader, InInputs.Initializer.BoundShaders.FragmentShader),
		  Device(InDevice), Layout(InLayout), Inputs(InInputs), Index(std::move(InIndex)), Key(std::move(InKey))
	{
	}

	auto FVulkanPipelineStateCacheManager::CompileGraphicsPipeline(
		const FVulkanGraphicsPipelineInputs& Inputs, vk::PipelineLayout Layout) -> vk::ResultValue<vk::Pipeline>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.CompileGraphicsPipeline");
		const auto& Initializer = Inputs.Initializer;
		checkf(Initializer.RenderTargetLayout.IsValid(), "Graphics pipeline render target layout is invalid.");
		checkf(Initializer.BoundShaders.VertexShader != nullptr,
			"Graphics pipeline requires a vertex shader.");
		checkf(Initializer.BoundShaders.FragmentShader != nullptr,
			"Graphics pipeline requires a fragment shader.");
		checkf(Initializer.VertexDeclaration != nullptr,
			"Graphics pipeline requires a vertex declaration.");
		const auto* RenderPass = Device.GetRenderPassManager().GetOrCreateRenderPass(Initializer.RenderTargetLayout);

		std::vector<vk::PipelineShaderStageCreateInfo> ShaderStages = MakeShaderStageCreateInfos(Initializer.BoundShaders);

		std::vector<vk::DynamicState> DynamicStates = {
			vk::DynamicState::eViewport,
			vk::DynamicState::eScissor,
			vk::DynamicState::eDepthBias
		};

		vk::PipelineDynamicStateCreateInfo DynamicStateInfo;
		DynamicStateInfo.setDynamicStates(DynamicStates);

		std::vector<vk::VertexInputBindingDescription> BindingDescriptions;
		std::vector<vk::VertexInputAttributeDescription> AttributeDescriptions;
		const auto* VertexShader = static_cast<const FVulkanShader*>(
			Initializer.BoundShaders.VertexShader);

		const FRHIVertexDeclaration* VertexDeclarationElements = Initializer.VertexDeclaration;
		for (auto& Element : VertexDeclarationElements->GetElements())
		{
			if (Element.Type == EVertexElementType::None)
			{
				break;
			}
			if (VertexShader->HasReflectedVertexInputs()
				&& !VertexShader->ConsumesVertexAttribute(Element.AttributeIndex))
			{
				continue;
			}

			// Check if this stream index already has a binding
			bool bBindingExists = false;
			for (auto& Existing : BindingDescriptions)
			{
				if (Existing.binding == Element.StreamIndex)
				{
					bBindingExists = true;
					break;
				}
			}
			if (!bBindingExists)
			{
				vk::VertexInputBindingDescription BindingDescription;
				BindingDescription
					.setBinding(Element.StreamIndex)
					.setStride(Element.Stride)
					.setInputRate(Element.InputRate ==
						FRHIVertexElementIdentity::EInputRate::Instance
							? vk::VertexInputRate::eInstance
							: vk::VertexInputRate::eVertex);
				BindingDescriptions.push_back(BindingDescription);
			}

			vk::VertexInputAttributeDescription AttributeDescription;
			AttributeDescription
				.setLocation(Element.AttributeIndex)
				.setBinding(Element.StreamIndex)
				.setFormat(ToVulkan_VertexElementType(Element.Type))
				.setOffset(Element.Offset);

			AttributeDescriptions.push_back(AttributeDescription);
		}

		vk::PipelineVertexInputStateCreateInfo VertexInputInfo;
		VertexInputInfo
			.setVertexBindingDescriptions(BindingDescriptions)
			.setVertexAttributeDescriptions(AttributeDescriptions);

		vk::PipelineInputAssemblyStateCreateInfo InputAssemblyInfo;
		InputAssemblyInfo
			.setTopology(ToVulkan_PrimitiveTopology(Initializer.PrimitiveTopology))
			.setPrimitiveRestartEnable(vk::False);

		// Viewports and scissors will be set dynamically, so we don't need to specify them here, but we still need to specify the count
		vk::PipelineViewportStateCreateInfo ViewportStateInfo;
		ViewportStateInfo.setViewportCount(1).setScissorCount(1);

		vk::PipelineRasterizationStateCreateInfo RasterizerInfo;
		RasterizerInfo
			.setDepthClampEnable(Initializer.RasterizerState->GetInitializer().bEnableDepthClamp)
			.setLineWidth(Initializer.RasterizerState->GetInitializer().LineWidth)
			.setRasterizerDiscardEnable(vk::False)
			.setPolygonMode(ToVulkan_PolygonMode(
				Initializer.RasterizerState->GetInitializer().PolygonMode))
			.setCullMode(ToVulkan_CullMode(Initializer.RasterizerState->GetInitializer().CullMode))
			.setFrontFace(ToVulkan_FrontFace(
				Initializer.RasterizerState->GetInitializer().FrontFace))
			.setDepthBiasEnable(Initializer.RasterizerState->GetInitializer().bEnableDepthBias)
			.setDepthBiasConstantFactor(0.0f)
			.setDepthBiasClamp(0.0f)
			.setDepthBiasSlopeFactor(0.0f);

		vk::PipelineMultisampleStateCreateInfo MultiSamplingInfo;
		MultiSamplingInfo
			.setSampleShadingEnable(vk::False)
			.setRasterizationSamples(ToVulkan_SampleCount(Initializer.MultisampleState.RasterSamples))
			.setMinSampleShading(1.0f)
			.setPSampleMask(nullptr)
			.setAlphaToCoverageEnable(Initializer.MultisampleState.bEnableAlphaToCoverage)
			.setAlphaToOneEnable(vk::False);

		vk::PipelineDepthStencilStateCreateInfo DepthStencilInfo;
		const FDepthStencilStateInitializerRHI& DepthStencilState = Initializer.DepthStencilState->GetInitializer();
		DepthStencilInfo.setDepthTestEnable(DepthStencilState.bEnableTest)
			.setDepthWriteEnable(DepthStencilState.bEnableWrite)
			.setDepthCompareOp(ToVulkan_DepthCompareOp(
				DepthStencilState.CompareOp))
			.setDepthBoundsTestEnable(false)
			.setStencilTestEnable(DepthStencilState.bEnableStencil)
			.setFront(ToVulkan_StencilFace(DepthStencilState.FrontFace, DepthStencilState))
			.setBack(ToVulkan_StencilFace(DepthStencilState.BackFace, DepthStencilState));

		std::vector<vk::PipelineColorBlendAttachmentState> ColorBlendAttachments;
		ColorBlendAttachments.reserve(Initializer.RenderTargetLayout.NumColorRenderTargets);
		for (uint32 Index = 0; Index < Initializer.RenderTargetLayout.NumColorRenderTargets; ++Index)
		{
			const FRHIColorBlendState& BlendState = Initializer.BlendState->GetInitializer()[Index];
			ColorBlendAttachments.emplace_back()
				.setColorWriteMask(ToVulkan_ColorWriteMask(BlendState.ColorWriteMask))
				.setBlendEnable(BlendState.bEnable ? vk::True : vk::False)
				.setSrcColorBlendFactor(ToVulkan_BlendFactor(BlendState.SrcColorFactor))
				.setDstColorBlendFactor(ToVulkan_BlendFactor(BlendState.DstColorFactor))
				.setColorBlendOp(ToVulkan_BlendOp(BlendState.ColorOp))
				.setSrcAlphaBlendFactor(ToVulkan_BlendFactor(BlendState.SrcAlphaFactor))
				.setDstAlphaBlendFactor(ToVulkan_BlendFactor(BlendState.DstAlphaFactor))
				.setAlphaBlendOp(ToVulkan_BlendOp(BlendState.AlphaOp));
		}
		vk::PipelineColorBlendStateCreateInfo ColorBlending;
		ColorBlending
			.setLogicOpEnable(vk::False)
			.setLogicOp(vk::LogicOp::eCopy)
			.setAttachments(ColorBlendAttachments)
			.setBlendConstants({0.0f, 0.0f, 0.0f, 0.0f});

		vk::GraphicsPipelineCreateInfo Info;
		Info
			.setStages(ShaderStages)
			.setPDynamicState(&DynamicStateInfo)
			.setPVertexInputState(&VertexInputInfo)
			.setPInputAssemblyState(&InputAssemblyInfo)
			.setPViewportState(&ViewportStateInfo)
			.setPRasterizationState(&RasterizerInfo)
			.setPMultisampleState(&MultiSamplingInfo)
			.setPDepthStencilState(&DepthStencilInfo)
			.setPColorBlendState(&ColorBlending)
			.setLayout(Layout)
			.setRenderPass(RenderPass->GetHandle())
			.setSubpass(0)
			.setBasePipelineHandle(nullptr)
			.setBasePipelineIndex(-1);

		vk::Pipeline Pipeline{};
		const auto Result = Device.GetHandle().createGraphicsPipelines(GlobalPSOCache, 1, &Info, nullptr, &Pipeline, *PipelineDispatch);
		return {Result, Pipeline};
	}

	FVulkanGraphicsPipelineState::~FVulkanGraphicsPipelineState()
	{
		CheckRHIExecutionThread();
		{
			std::lock_guard Lock(Index->Mutex);
			const auto It = Index->Objects.find(Key);
			if (It != Index->Objects.end() && It->second == this) Index->Objects.erase(It);
		}
		DeleteVkPipeline();
		Device.NotifyDeleted_GraphicsPipeline(this);
	}

	auto FVulkanGraphicsPipelineState::GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout&
	{
		return Layout.GetDescriptorSetsLayout();
	}

	auto FVulkanGraphicsPipelineState::PushConstants(FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* pValues) const -> void
	{
		FVulkanCommandBuffer* CmdBuffer = InContext.GetCommandBuffer();
		CmdBuffer->GetHandle().pushConstants(GetPipelineLayout(), ToVulkan_ShaderStageFlags(StageFlags), Offset, Size, pValues);
	}

	FVulkanComputePipelineState::FVulkanComputePipelineState(
		FVulkanDevice& InDevice,
		FComputePipelineStateKey InKey, const FVulkanLayout& InLayout, vk::Pipeline InPipeline)
		: Device(InDevice), Layout(InLayout), Pipeline(InPipeline), Key(std::move(InKey))
	{
	}

	auto FVulkanPipelineStateCacheManager::CompileComputePipeline(
		const FVulkanComputePipelineInputs& Inputs, vk::PipelineLayout Layout) -> vk::ResultValue<vk::Pipeline>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.CompileComputePipeline");
		const auto* Shader = static_cast<const FVulkanShader*>(Inputs.Initializer.ComputeShader);
		vk::PipelineShaderStageCreateInfo StageInfo;
		StageInfo.setStage(vk::ShaderStageFlagBits::eCompute)
			.setModule(Shader->GetShaderModule())
			.setPName(Shader->GetEntryPoint());
		vk::ComputePipelineCreateInfo Info;
		Info.setStage(StageInfo).setLayout(Layout);
		vk::Pipeline Pipeline{};
		const auto Result = Device.GetHandle().createComputePipelines(GlobalPSOCache, 1, &Info, nullptr, &Pipeline, *PipelineDispatch);
		return {Result, Pipeline};
	}

	FVulkanComputePipelineState::~FVulkanComputePipelineState()
	{
		CheckRHIExecutionThread();
		Device.NotifyDeleted_ComputePipeline(this);
		Device.GetDeferredDeletionQueue().EnqueueResource(
			FDeferredDeletionQueue::EType::Pipeline, Pipeline);
	}

	auto FVulkanComputePipelineState::Bind(FVulkanCommandBuffer& CmdBuffer) -> void
	{
		CmdBuffer.PinPipeline(Pipeline);
		CmdBuffer.BindPipeline(vk::PipelineBindPoint::eCompute, Pipeline);
	}

	auto FVulkanComputePipelineState::GetDescriptorSetsLayout() const
		-> const FVulkanDescriptorSetsLayout&
	{
		return Layout.GetDescriptorSetsLayout();
	}

	auto FVulkanComputePipelineState::PushConstants(
		FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags,
		uint32 Offset, uint32 Size, const void* Values) const -> void
	{
		InContext.GetCommandBuffer()->GetHandle().pushConstants(GetPipelineLayout(),
			ToVulkan_ShaderStageFlags(StageFlags), Offset, Size, Values);
	}

	FVulkanPipelineStateCacheManager::FVulkanPipelineStateCacheManager(FVulkanDevice& InDevice)
		: Device(InDevice), GraphicsIndex(std::make_shared<FVulkanGraphicsIndex>()), PipelineDispatch(&VULKAN_HPP_DEFAULT_DISPATCHER)
	{
		InitAndLoad();
	}

	FVulkanPipelineStateCacheManager::~FVulkanPipelineStateCacheManager()
	{
		for (auto& State : LRU) State->LRUNode.reset();
		SavePSOCache();
		if (GlobalPSOCache)
		{
			Device.GetHandle().destroyPipelineCache(GlobalPSOCache);
			GlobalPSOCache = nullptr;
		}
	}

	void FVulkanPipelineStateCacheManager::LRUTouch(FVulkanGraphicsPipelineState& State)
	{
		check(State.LRUNode && State.Pipeline);
		LRU.splice(LRU.begin(), LRU, *State.LRUNode);
	}

	void FVulkanPipelineStateCacheManager::LRURemove(FVulkanGraphicsPipelineState& State, FRHICacheStatistics& Stats)
	{
		const auto Node = *State.LRUNode;
		State.LRUNode.reset();
		State.DeleteVkPipeline();
		LRU.erase(Node);
		++Stats.Evictions;
		Stats.Occupancy = LRU.size();
	}

	void FVulkanPipelineStateCacheManager::LRUAdd(const TRefCountPtr<FVulkanGraphicsPipelineState>& State,
		FRHICacheStatistics& Stats)
	{
		check(!State->LRUNode && State->Pipeline);
		if (LRU.size() >= Stats.Capacity) LRURemove(*LRU.back(), Stats);
		LRU.push_front(State);
		State->LRUNode = LRU.begin();
		Stats.Occupancy = LRU.size();
	}

	auto FVulkanPipelineStateCacheManager::FindCompute(const FComputePipelineStateKey& Key, FRHICacheStatistics& Stats)
		-> TRefCountPtr<FVulkanComputePipelineState>
	{
		const auto It = ComputePipelineEntries.find(Key);
		if (It == ComputePipelineEntries.end() || !It->second->TryAddRef()) return {};
		++Stats.Hits;
		return {It->second, false};
	}

	void FVulkanPipelineStateCacheManager::NotifyDeletedComputePipeline(FVulkanComputePipelineState* State)
	{
		auto Access = Device.AccessPipelineCacheStatistics();
		const auto It = ComputePipelineEntries.find(State->GetKey());
		// A deferred destructor must not unlink a newer object for the same key.
		if (It == ComputePipelineEntries.end() || It->second != State) return;
		ComputePipelineEntries.erase(It);
		Access.Get().ComputePipelines.Occupancy = ComputePipelineEntries.size();
	}

	auto FVulkanPipelineStateCacheManager::FindOrAddLayout(const std::shared_ptr<const FPipelineLayoutDesc>& Key)
		-> const FVulkanLayout&
	{
		// CreationMutex serializes lookup and construction. Publish a valid
		// layout even if the subsequent PSO compilation fails.
		const auto [It, Inserted] = LayoutMap.try_emplace(Key, Device, *Key);
		auto Access = Device.AccessPipelineCacheStatistics();
		auto& Stats = Access.Get().StructuralLayouts;
		if (Inserted)
		{
			++Stats.Misses;
			++Stats.NativeCreations;
			Stats.Occupancy = LayoutMap.size();
		}
		else ++Stats.Hits;
		return It->second;
	}

	template<typename TKey, typename TInitializer>
	auto FVulkanPipelineStateCacheManager::GetOrCreatePipeline(const TKey& Key, std::string_view DebugName,
		const TInitializer& Initializer, EGraphicsPipelinePurpose Purpose, FVulkanCommandBuffer* Recording)
	{
		constexpr bool Graphics = std::same_as<TKey, FGraphicsPipelineStateKey>;
		using FState = std::conditional_t<Graphics, FVulkanGraphicsPipelineState, FVulkanComputePipelineState>;
		using FInputs = std::conditional_t<Graphics, FVulkanGraphicsPipelineInputs, FVulkanComputePipelineInputs>;
		const bool Runtime = Purpose == EGraphicsPipelinePurpose::Runtime;
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = Graphics ? StatsAccess.Get().GraphicsPipelines : StatsAccess.Get().ComputePipelines;
		auto Acquire = [&](TRefCountPtr<FState> State) {
			if constexpr (Graphics)
			{
				if (Recording && State)
				{
					// Pin before eviction can detach the handle. Record outside the cache lock.
					const auto Handle = State->Pipeline;
					Recording->PinPipeline(Handle);
					StatsAccess.unlock();
					Recording->BindPipeline(vk::PipelineBindPoint::eGraphics, Handle);
				}
			}
			return State;
		};
		auto FindReady = [&]() -> TRefCountPtr<FState> {
			if constexpr (Graphics)
			{
				auto Live = GraphicsIndex->Find(Key);
				if (!Live) return {};
				if (Runtime)
				{
					if (!Live->LRUNode || Live.GetReference() == ReservedGraphics) return {};
					LRUTouch(*Live);
				}
				else if (Purpose == EGraphicsPipelinePurpose::RetainedPrecache && !Live->Pipeline) return {};
				++Stats.Hits;
				return Live;
			}
			else return FindCompute(Key, Stats);
		};
		if (auto Ready = FindReady()) return Acquire(std::move(Ready));
		StatsAccess.unlock();
		std::lock_guard CreatorLock(CreationMutex);
		StatsAccess.lock();
		if (auto Ready = FindReady()) return Acquire(std::move(Ready));

		TRefCountPtr<FState> Candidate;
		if constexpr (Graphics)
		{
			Candidate = GraphicsIndex->Find(Key);
			if (Candidate && Candidate->Pipeline)
			{
				++Stats.Hits;
				LRUAdd(Candidate, Stats);
				return Acquire(std::move(Candidate));
			}
			if (Runtime && LRU.size() >= Stats.Capacity) ReservedGraphics = LRU.back().GetReference();
		}
		++Stats.Misses;
		StatsAccess.unlock();

		const auto& Layout = Candidate ? Candidate->Layout : FindOrAddLayout(Key.PipelineLayout);
		const FInputs Inputs(Initializer, DebugName);
		const auto Creation = [&] {
			if constexpr (Graphics) return CompileGraphicsPipeline(Inputs, Layout.GetPipelineLayout());
			else return CompileComputePipeline(Inputs, Layout.GetPipelineLayout());
		}();
		vk::UniquePipeline Native(Creation.value, Device.GetHandle());
		if (Creation.result != vk::Result::eSuccess)
		{
			if (!IsVulkanPipelineCompilationFailure(Creation.result))
				TerminateVulkanFailure(Creation.result, Graphics ? "Vulkan graphics pipeline creation" : "Vulkan compute pipeline creation");
			DURIN_ERROR("Vulkan {} pipeline '{}' compilation failed (native={}).", Graphics ? "graphics" : "compute", DebugName, static_cast<int32>(Creation.result));
			StatsAccess.lock();
			++Stats.FailedCandidates;
			if constexpr (Graphics) ReservedGraphics = nullptr;
			StatsAccess.unlock();
			return TRefCountPtr<FState>{};
		}
		auto& DebugUtils = Device.GetRHI().GetDebugUtils();
		DebugUtils.NameObjectLazy(*Native, [&] {
			return DebugName.empty() ? DebugUtils.MakeInternalName(Graphics ? "GraphicsPipeline" : "ComputePipeline")
				: std::string(DebugName);
		});
		if constexpr (Graphics)
		{
			if (!Candidate)
			{
				Candidate = new FState(Device, Inputs, Key, Layout, GraphicsIndex);
				const auto& Desc = Candidate->Inputs.Initializer.PipelineLayout;
				uint64 Bytes = PipelineMetadataBytes(Key) + Candidate->Inputs.DebugName.capacity()
					+ Desc.BindingLayouts.capacity() * sizeof(FBindingLayout)
					+ Desc.PushConstantRanges.capacity() * sizeof(FPushConstantRange);
				for (const auto& Set : Desc.BindingLayouts) Bytes += Set.BindingLayouts.capacity() * sizeof(FBindingLayoutItem);
				Candidate->MetadataReservation = Device.ReserveNativeMetadata(Bytes);
			}
			if (Purpose == EGraphicsPipelinePurpose::Precache) Native.reset();
		}
		else
		{
			Candidate = new FState(Device, Key, Layout, *Native);
			Native.release();
			Candidate->MetadataReservation = Device.ReserveNativeMetadata(PipelineMetadataBytes(Key));
		}

		StatsAccess.lock();
		++Stats.NativeCreations;
		if constexpr (Graphics)
		{
			ReservedGraphics = nullptr;
			Candidate->Pipeline = Native.release();
			{
				std::lock_guard Lock(GraphicsIndex->Mutex);
				GraphicsIndex->Objects.insert_or_assign(Key, Candidate.GetReference());
			}
			if (Runtime) LRUAdd(Candidate, Stats);
		}
		else
		{
			ComputePipelineEntries.insert_or_assign(Key, Candidate.GetReference());
			Stats.Occupancy = ComputePipelineEntries.size();
		}
		return Acquire(std::move(Candidate));
	}

	void FVulkanGraphicsPipelineState::Bind(FVulkanCommandBuffer& CmdBuffer)
	{
		if (!Device.GetPipelineStateCache().GetOrCreatePipeline(Key, Inputs.DebugName, Inputs.Initializer,
			EGraphicsPipelinePurpose::Runtime, &CmdBuffer))
			RHITerminateOnFailure("Vulkan graphics pipeline bind", "recreation failed");
	}

	auto FVulkanPipelineStateCacheManager::GetOrCreateGraphicsPipelineState(
		const FGraphicsPipelineStateInitializer& Initializer, const FGraphicsPipelineStateKey& Key,
		std::string_view DebugName, EGraphicsPipelinePurpose Purpose)
		-> TRefCountPtr<FVulkanGraphicsPipelineState>
	{
		return GetOrCreatePipeline(Key, DebugName, Initializer, Purpose);
	}

	auto FVulkanPipelineStateCacheManager::GetOrCreateComputePipelineState(
		const FComputePipelineStateInitializer& Initializer, const FComputePipelineStateKey& Key, std::string_view DebugName)
		-> TRefCountPtr<FVulkanComputePipelineState>
	{
		return GetOrCreatePipeline(Key, DebugName, Initializer);
	}

	auto FVulkanPipelineStateCacheManager::TrimUnusedGraphicsPipelines() -> void
	{
		std::unique_lock CreatorLock(CreationMutex, std::try_to_lock);
		if (!CreatorLock.owns_lock()) return;
		auto Access = Device.AccessPipelineCacheStatistics();
		constexpr size_t MaxUnused = 64;
		size_t Unused = 0;
		for (auto It = LRU.begin(); It != LRU.end();)
		{
			auto& State = **It++;
			if (State.GetRefCount() == 1 && ++Unused > MaxUnused)
				LRURemove(State, Access.Get().GraphicsPipelines);
		}
	}

	auto FVulkanPipelineStateCacheManager::CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend
	{
		FRHIPipelineCompileBackend Backend;
		Backend.FindGraphics = [this](const FGraphicsPipelineStateKey& Key) -> FGraphicsPipelineStateRHIRef {
			auto Access = Device.AccessPipelineCacheStatistics();
			auto Live = GraphicsIndex->Find(Key);
			if (!Live || !Live->Pipeline) return {};
			++Access.Get().GraphicsPipelines.Hits;
			return Live;
		};
		Backend.CreateGraphics = [this](const FRHIGraphicsPipelineCreationInputs& Inputs,
			const FGraphicsPipelineStateKey& Key) -> FGraphicsPipelineStateRHIRef {
			return GetOrCreateGraphicsPipelineState(Inputs.Initializer, Key, Inputs.DebugName, Inputs.Purpose);
		};
		Backend.FindCompute = [this](const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef {
			auto Access = Device.AccessPipelineCacheStatistics();
			return FindCompute(Key, Access.Get().ComputePipelines);
		};
		Backend.CreateCompute = [this](const FRHIComputePipelineCreationInputs& Inputs,
			const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef {
			return GetOrCreateComputePipelineState(Inputs.Initializer, Key, Inputs.DebugName);
		};
		Backend.ReserveMetadata = [this](uint64 Bytes) { return Device.ReserveCacheMetadata(Bytes); };
		return Backend;
	}

	namespace
	{
		template<typename TInitializer>
		auto CreatePipelineState(FVulkanDynamicRHI& RHI, FVulkanDevice* Device,
			FName DebugName, const TInitializer& Initializer)
			-> std::conditional_t<std::same_as<TInitializer, FGraphicsPipelineStateInitializer>,
				FGraphicsPipelineStateRHIRef, FComputePipelineStateRHIRef>
		{
			constexpr bool Graphics = std::same_as<TInitializer, FGraphicsPipelineStateInitializer>;
			constexpr std::string_view Kind = Graphics ? "graphics pipeline" : "compute pipeline";
			if (!Device) return nullptr;
			char NameBuffer[FName::StringBufferSize];
			std::string_view Name = DebugName.GetPlainNameView();
			if (DebugName.HasNumber())
			{
				size_t Length = 0;
				require(DebugName.TryWriteString(NameBuffer, Length));
				Name = std::string_view(NameBuffer, Length);
			}
			auto ValidationResult = [&] {
				if constexpr (Graphics) return BuildGraphicsPipelineStateKey(Initializer, RHI.RHIGetCapabilities());
				else return BuildComputePipelineStateKey(Initializer, RHI.RHIGetCapabilities());
			}();
			if (!ValidationResult)
			{
				DURIN_ERROR("Invalid {} '{}': {}", Kind, Name, ToString(ValidationResult.error()));
				RHITerminateOnFailure("Vulkan pipeline creation", "invalid description");
			}
			const auto& Key = *ValidationResult;
			auto& Manager = Device->GetPipelineStateCache();
			// Required synchronous creation is independent of optional precache admission.
			if constexpr (Graphics)
				return Manager.GetOrCreateGraphicsPipelineState(Initializer, Key, Name);
			else
				return Manager.GetOrCreateComputePipelineState(Initializer, Key, Name);
		}
	}

	auto FVulkanDynamicRHI::RHICreateGraphicsPipelineState(FName DebugName, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> FGraphicsPipelineStateRHIRef
	{
		return CreatePipelineState(*this, Device, DebugName, Initializer);
	}
	auto FVulkanDynamicRHI::RHICreateComputePipelineState(FName DebugName, const FComputePipelineStateInitializer& Initializer) noexcept -> FComputePipelineStateRHIRef
	{
		return CreatePipelineState(*this, Device, DebugName, Initializer);
	}

	auto FVulkanDynamicRHI::RHIGetPipelineCacheStatistics() const -> FRHIPipelineCacheStatistics
	{
		return Device ? Device->GetPipelineCacheStatistics() : FRHIPipelineCacheStatistics{};
	}

	auto FVulkanDynamicRHI::RHIResetPipelineCacheStatistics() -> void
	{
		if (Device) Device->ResetPipelineCacheStatistics();
	}
} // namespace Durin::VulkanRHI
