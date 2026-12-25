#include "HAL/FileManager.h"
#include "Backend/RHIPipelineStateCacheBackend.h"

#include "Backend/RHICreation.h"
#include "VulkanPipeline.h"

#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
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
			return Bytes * 3 + sizeof(FVulkanGraphicsPipelineState); // Object, live index and LRU.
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

	FVulkanGraphicsGeneration::~FVulkanGraphicsGeneration()
	{
		if (Handle) Device.GetDeferredDeletionQueue().EnqueueResource(FDeferredDeletionQueue::EType::Pipeline, Handle);
	}

	FVulkanGraphicsPipelineState::FVulkanGraphicsPipelineState(FVulkanDevice& InDevice,
		const FVulkanGraphicsPipelineInputs& InInputs, FGraphicsPipelineStateKey InKey,
		std::shared_ptr<const FVulkanLayout> InLayout, std::shared_ptr<FVulkanGraphicsIndex> InIndex)
		: FRHIGraphicsPipelineState(InInputs.Initializer.BoundShaders.VertexShader, InInputs.Initializer.BoundShaders.FragmentShader),
		  Device(InDevice), Layout(std::move(InLayout)), Inputs(InInputs), Index(std::move(InIndex)), Key(std::move(InKey))
	{
	}

	auto FVulkanPipelineManager::CompileGraphicsPipeline(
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
		const auto Result = Device.GetHandle().createGraphicsPipelines(DriverPipelineCache, 1, &Info, nullptr, &Pipeline, *PipelineDispatch);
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
		Device.NotifyDeleted_GraphicsPipeline(this);
	}

	auto FVulkanGraphicsPipelineState::Bind(FVulkanCommandBuffer& CmdBuffer)
		-> std::shared_ptr<FVulkanGraphicsGeneration>
	{
		auto Native = Device.GetPipelineManager().LRUTouch(*this);
		if (!Native) RHITerminateOnFailure("Vulkan graphics pipeline bind", "recreation failed");
		CmdBuffer.BindPipeline(vk::PipelineBindPoint::eGraphics, Native->Handle);
		return Native;
	}

	auto FVulkanGraphicsPipelineState::GetDescriptorSetsLayout() const -> const FVulkanDescriptorSetsLayout&
	{
		check(Layout);
		return Layout->GetDescriptorSetsLayout();
	}

	auto FVulkanGraphicsPipelineState::PushConstants(FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* pValues) const -> void
	{
		FVulkanCommandBuffer* CmdBuffer = InContext.GetCommandBuffer();
		CmdBuffer->GetHandle().pushConstants(GetPipelineLayout(), ToVulkan_ShaderStageFlags(StageFlags), Offset, Size, pValues);
	}

	FVulkanComputePipelineState::FVulkanComputePipelineState(
		FVulkanDevice& InDevice,
		FComputePipelineStateKey InKey, std::shared_ptr<const FVulkanLayout> InLayout, vk::Pipeline InPipeline)
		: Device(InDevice), Layout(std::move(InLayout)), Pipeline(InPipeline), Key(std::move(InKey))
	{
	}

	auto FVulkanPipelineManager::CompileComputePipeline(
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
		const auto Result = Device.GetHandle().createComputePipelines(DriverPipelineCache, 1, &Info, nullptr, &Pipeline, *PipelineDispatch);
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
		CmdBuffer.BindPipeline(vk::PipelineBindPoint::eCompute, Pipeline);
	}

	auto FVulkanComputePipelineState::GetDescriptorSetsLayout() const
		-> const FVulkanDescriptorSetsLayout&
	{
		return Layout->GetDescriptorSetsLayout();
	}

	auto FVulkanComputePipelineState::PushConstants(
		FVulkanCommandListContext& InContext, EShaderStageFlags StageFlags,
		uint32 Offset, uint32 Size, const void* Values) const -> void
	{
		InContext.GetCommandBuffer()->GetHandle().pushConstants(GetPipelineLayout(),
			ToVulkan_ShaderStageFlags(StageFlags), Offset, Size, Values);
	}

	FVulkanPipelineManager::FVulkanPipelineManager(FVulkanDevice& InDevice)
		: Device(InDevice), GraphicsIndex(std::make_shared<FVulkanGraphicsIndex>()), PipelineDispatch(&VULKAN_HPP_DEFAULT_DISPATCHER)
	{
		InitializeDriverPipelineCache();
	}

	FVulkanPipelineManager::~FVulkanPipelineManager()
	{
		SaveDriverPipelineCache();
		if (DriverPipelineCache)
		{
			Device.GetHandle().destroyPipelineCache(DriverPipelineCache);
			DriverPipelineCache = nullptr;
		}
	}

	template<typename TCache, typename TInitializer>
	auto FVulkanPipelineManager::GetOrCreatePipeline(TCache& Cache, const typename TCache::FKey& Key,
		std::string_view DebugName, const TInitializer& Initializer, EGraphicsPipelinePurpose Purpose)
	{
		constexpr bool Graphics = std::same_as<typename TCache::FKey, FGraphicsPipelineStateKey>;
		using FState = std::conditional_t<Graphics, FVulkanGraphicsPipelineState, FVulkanComputePipelineState>;
		using FInputs = std::conditional_t<Graphics, FVulkanGraphicsPipelineInputs, FVulkanComputePipelineInputs>;
		// Snapshot under the cache lock. A concurrent eviction can detach the handle
		// immediately after lookup, even when the caller still owns the PSO.
		auto Snapshot = [](TRefCountPtr<FState> Pipeline) {
			if constexpr (Graphics)
			{
				struct FAcquisition
				{
					TRefCountPtr<FState> State;
					std::shared_ptr<FVulkanGraphicsGeneration> Generation;
				};
				auto Native = Pipeline ? Pipeline->Generation : nullptr;
				return FAcquisition{std::move(Pipeline), std::move(Native)};
			}
			else return Pipeline;
		};
		const bool Runtime = Purpose == EGraphicsPipelinePurpose::Runtime;
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		auto& Stats = Graphics ? StatsAccess.Get().GraphicsPipelines : StatsAccess.Get().ComputePipelines;
		auto FindReady = [&]() -> TRefCountPtr<FState> {
			if constexpr (Graphics)
			{
				if (!Runtime)
				{
					auto Live = GraphicsIndex->Find(Key);
					// A live object proves successful compilation even after eviction.
					// Only retained warm-up needs to restore the native generation.
					if (!Live || (Purpose == EGraphicsPipelinePurpose::RetainedPrecache && !Live->Generation)) return {};
					++Stats.Hits;
					return Live;
				}
			}
			return Cache.Find(Key, Stats);
		};
		if (auto Ready = FindReady()) return Snapshot(std::move(Ready));
		StatsAccess.unlock();
		std::lock_guard CreatorLock(CreationMutex);
		StatsAccess.lock();
		if (auto Ready = FindReady()) return Snapshot(std::move(Ready));

		TRefCountPtr<FState> Candidate;
		std::shared_ptr<const FVulkanLayout> Layout;
		if constexpr (Graphics)
		{
			Candidate = GraphicsIndex->Find(Key);
			if (Candidate)
			{
				if (Candidate->Generation)
				{
					// Promote an explicitly retained warm-up without recompiling.
					++Stats.Hits;
					Cache.ReserveSlot(Stats);
					return Snapshot(Cache.Publish(Key, std::move(Candidate), Stats));
				}
				Layout = Candidate->Layout;
			}
		}
		++Stats.Misses;
		if (Runtime) Cache.ReserveSlot(Stats);
		auto& LayoutStats = StatsAccess.Get().StructuralLayouts;
		const auto Existing = LayoutMap.find(Key.PipelineLayout);
		const bool bNewLayout = !Layout && Existing == LayoutMap.end();
		if (bNewLayout) ++LayoutStats.Misses;
		else if (!Layout)
		{
			++LayoutStats.Hits;
			Layout = Existing->second.Layout;
		}
		StatsAccess.unlock();

		if (bNewLayout) Layout = std::make_shared<FVulkanLayout>(Device, *Key.PipelineLayout);
		const FInputs Inputs(Initializer, DebugName);
		const auto Creation = [&] {
			if constexpr (Graphics) return CompileGraphicsPipeline(Inputs, Layout->GetPipelineLayout());
			else return CompileComputePipeline(Inputs, Layout->GetPipelineLayout());
		}();
		vk::UniquePipeline Native(Creation.value, Device.GetHandle());
		if (Creation.result != vk::Result::eSuccess)
		{
			if (!IsVulkanPipelineCompilationFailure(Creation.result))
				TerminateVulkanFailure(Creation.result, Graphics ? "Vulkan graphics pipeline creation" : "Vulkan compute pipeline creation");
			DURIN_ERROR("Vulkan {} pipeline '{}' compilation failed (native={}).", Graphics ? "graphics" : "compute", DebugName, static_cast<int32>(Creation.result));
			StatsAccess.lock();
			++Stats.FailedCandidates;
			Cache.CancelReservation();
			StatsAccess.unlock();
			return Snapshot({});
		}
		auto& DebugUtils = Device.GetRHI().GetDebugUtils();
		DebugUtils.NameObjectLazy(*Native, [&] {
			return DebugName.empty() ? DebugUtils.MakeInternalName(Graphics ? "GraphicsPipeline" : "ComputePipeline")
				: std::string(DebugName);
		});
		std::shared_ptr<FVulkanGraphicsGeneration> Generation;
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
			else
			{
				Generation = std::make_shared<FVulkanGraphicsGeneration>(Device, Layout);
				Generation->Metadata = Device.ReserveNativeMetadata(sizeof(FVulkanGraphicsGeneration));
				Generation->Handle = Native.release();
			}
		}
		else
		{
			Candidate = new FState(Device, Key, Layout, *Native);
			Native.release();
			Candidate->MetadataReservation = Device.ReserveNativeMetadata(PipelineMetadataBytes(Key));
		}

		// Publish both entries only after compilation succeeds. CreationMutex
		// keeps the layout iterator stable while the statistics lock is released.
		StatsAccess.lock();
		if (bNewLayout)
		{
			if (LayoutMap.size() >= LayoutStats.Capacity)
			{
				const auto Victim = std::ranges::min_element(LayoutMap, {}, [](const auto& Entry) { return Entry.second.LastUsed; });
				LayoutMap.erase(Victim);
				++LayoutStats.Evictions;
			}
			LayoutMap.emplace(Key.PipelineLayout, FLayoutCacheEntry{Layout, ++LayoutAccessSerial});
			++LayoutStats.NativeCreations;
			LayoutStats.Occupancy = LayoutMap.size();
		}
		else if (Existing != LayoutMap.end()) Existing->second.LastUsed = ++LayoutAccessSerial;
		++Stats.NativeCreations;
		if constexpr (Graphics)
		{
			Candidate->Generation = std::move(Generation);
			{
				std::lock_guard Lock(GraphicsIndex->Mutex);
				GraphicsIndex->Objects.insert_or_assign(Key, Candidate.GetReference());
			}
			if (!Runtime) return Snapshot(std::move(Candidate));
		}
		return Snapshot(Cache.Publish(Key, std::move(Candidate), Stats));
	}

	auto FVulkanPipelineManager::LRUTouch(FVulkanGraphicsPipelineState& State)
		-> std::shared_ptr<FVulkanGraphicsGeneration>
	{
		return GetOrCreatePipeline(GraphicsPipelines, State.Key, State.Inputs.DebugName, State.Inputs.Initializer).Generation;
	}

	auto FVulkanPipelineManager::GetOrCreateGraphicsPipelineState(
		const FGraphicsPipelineStateInitializer& Initializer, FGraphicsPipelineStateKey Key, std::string_view DebugName)
		-> TRefCountPtr<FVulkanGraphicsPipelineState>
	{
		return GetOrCreatePipeline(GraphicsPipelines, Key, DebugName, Initializer).State;
	}

	auto FVulkanPipelineManager::GetOrCreateComputePipelineState(
		const FComputePipelineStateInitializer& Initializer, FComputePipelineStateKey Key, std::string_view DebugName)
		-> TRefCountPtr<FVulkanComputePipelineState>
	{
		return GetOrCreatePipeline(ComputePipelines, Key, DebugName, Initializer);
	}

	auto FVulkanPipelineManager::TrimUnusedPipelineStates() -> void
	{
		std::unique_lock CreatorLock(CreationMutex, std::try_to_lock);
		if (!CreatorLock.owns_lock()) return;
		auto Access = Device.AccessPipelineCacheStatistics();
		GraphicsPipelines.TrimUnused(Access.Get().GraphicsPipelines);
		ComputePipelines.TrimUnused(Access.Get().ComputePipelines);
	}

	namespace
	{
		constexpr uint32 PipelineCacheMagic = 0x43505544; // DUPC
		constexpr uint32 PipelineCacheSchema = 1;
		constexpr size_t PipelineCachePrefixBytes = 5 * sizeof(uint32) + VK_UUID_SIZE;
		// Bound the single file before allocating on either path. This disk budget
		// is independent of the graphics LRU and the driver's runtime allocation.
		constexpr size_t PipelineCacheMaximumBytes = 300 * 1024 * 1024;
		constexpr size_t PipelineCacheHeaderBytes = 4 * sizeof(uint32) + VK_UUID_SIZE;

		auto PipelineCachePath() -> std::filesystem::path
		{
			return std::filesystem::path(FPaths::LaunchSavedDir()) / "Vulkan" / "PipelineCache-v1.bin";
		}

		auto ReadU32(const FByteView Bytes, const size_t Offset) -> uint32
		{
			uint32 Value = 0;
			if (Offset + sizeof(Value) <= Bytes.size()) std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
			return Value;
		}
	}

	auto FVulkanPipelineManager::InitializeDriverPipelineCache() -> void
	{
		FByteBuffer FileBytes;
		FByteView InitialData;
		FRHIPipelineCacheStatistics Stats;
		const auto& Properties = Device.GetGpuProperties();
		const std::filesystem::path Path = PipelineCachePath();
		if (IFileManager::Get().FileExists(Path))
		{
			auto Loaded = FFileHelper::LoadFileToArray(Path, {.MaximumBytes = PipelineCacheMaximumBytes});
			if (Loaded) FileBytes = std::move(*Loaded);
			bool bCompatible = Loaded && FileBytes.size() >= PipelineCachePrefixBytes
				&& ReadU32(FileBytes, 0) == PipelineCacheMagic
				&& ReadU32(FileBytes, 4) == PipelineCacheSchema
				&& ReadU32(FileBytes, 8) == Properties.vendorID
				&& ReadU32(FileBytes, 12) == Properties.deviceID;
			const uint32 PayloadSize = ReadU32(FileBytes, 16);
			bCompatible = bCompatible && PayloadSize == FileBytes.size() - PipelineCachePrefixBytes
				&& std::memcmp(FileBytes.data() + 20, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
			if (bCompatible)
			{
				InitialData = FByteView(FileBytes).subspan(PipelineCachePrefixBytes);
				bCompatible = InitialData.size() >= PipelineCacheHeaderBytes
					&& ReadU32(InitialData, 0) == PipelineCacheHeaderBytes
					&& ReadU32(InitialData, 4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
					&& ReadU32(InitialData, 8) == Properties.vendorID
					&& ReadU32(InitialData, 12) == Properties.deviceID
					&& std::memcmp(InitialData.data() + 16, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
			}
			if (!bCompatible)
			{
				++Stats.PersistentRejects;
				InitialData = {};
				DURIN_WARN("Ignoring incompatible Vulkan pipeline cache '{}'.", Path.generic_string());
			}
		}

		vk::PipelineCacheCreateInfo CreateInfo;
		CreateInfo.setInitialDataSize(InitialData.size()).setPInitialData(InitialData.data());
		try
		{
			DriverPipelineCache = Device.GetHandle().createPipelineCache(CreateInfo);
			Device.GetRHI().GetDebugUtils().NameObject(
				DriverPipelineCache, "Durin.DriverPipelineCache");
			if (!InitialData.empty())
			{
				LoadedPipelineCacheHash = FXxHash128::HashBuffer(InitialData);
				++Stats.PersistentLoads;
				Stats.PersistentBytes = InitialData.size();
			}
		}
		catch (const vk::SystemError& Error)
		{
			TerminateVulkanFailure(static_cast<vk::Result>(Error.code().value()), "Vulkan native allocation");
			++Stats.PersistentRejects;
			DURIN_WARN("Vulkan rejected persisted pipeline cache '{}': {}. Using an empty cache.", Path.generic_string(), Error.what());
			DriverPipelineCache = Device.GetHandle().createPipelineCache({});
			Device.GetRHI().GetDebugUtils().NameObject(
				DriverPipelineCache, "Durin.DriverPipelineCache");
		}
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		StatsAccess.Get().PersistentLoads += Stats.PersistentLoads;
		StatsAccess.Get().PersistentRejects += Stats.PersistentRejects;
		StatsAccess.Get().PersistentBytes = Stats.PersistentBytes;
	}

	auto FVulkanPipelineManager::SaveDriverPipelineCache() -> void
	{
		try
		{
			if (!DriverPipelineCache) return;
			// Creation has stopped. Query the size before allocating and ask Vulkan
			// to write directly behind the wrapper, without a second payload copy.
			const auto Handle = Device.GetHandle();
			size_t Size = 0;
			auto Result = Handle.getPipelineCacheData(DriverPipelineCache, &Size, nullptr);
			if (Result != vk::Result::eSuccess || Size < PipelineCacheHeaderBytes
				|| Size > PipelineCacheMaximumBytes - PipelineCachePrefixBytes)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Cannot persist Vulkan cache (result={}, payload={}, file limit={}).",
					static_cast<int32>(Result), Size, PipelineCacheMaximumBytes);
				return;
			}
			FByteBuffer Bytes(PipelineCachePrefixBytes + Size);
			auto Written = Size;
			auto* Payload = Bytes.data() + PipelineCachePrefixBytes;
			Result = Handle.getPipelineCacheData(DriverPipelineCache, &Written, Payload);
			if (Result != vk::Result::eSuccess || Written != Size)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Incomplete Vulkan cache snapshot (result={}, expected={}, written={}).",
					static_cast<int32>(Result), Size, Written);
				return;
			}
			const auto Path = PipelineCachePath();
			if (LoadedPipelineCacheHash && *LoadedPipelineCacheHash == FXxHash128::HashBuffer(Payload, Size)
				&& IFileManager::Get().FileSize(Path) == static_cast<int64>(Bytes.size())) return;

			const auto WriteU32 = [&Bytes](size_t Offset, uint32 Value) { std::memcpy(Bytes.data() + Offset, &Value, sizeof(Value)); };
			const auto& Properties = Device.GetGpuProperties();
			WriteU32(0, PipelineCacheMagic);
			WriteU32(4, PipelineCacheSchema);
			WriteU32(8, Properties.vendorID);
			WriteU32(12, Properties.deviceID);
			WriteU32(16, static_cast<uint32>(Size));
			std::memcpy(Bytes.data() + 20, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE);
			if (auto Error = FFileHelper::SaveArrayToFileAtomically(Bytes, Path); !Error)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Could not save Vulkan pipeline cache: {}", Error.error().GetMessage());
				return;
			}
			auto Access = Device.AccessPipelineCacheStatistics();
			++Access.Get().PersistentSaves;
			Access.Get().PersistentBytes = Size;
		}
		catch (const std::exception& Error)
		{
			++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
			DURIN_WARN("Could not query Vulkan pipeline cache for persistence: {}", Error.what());
		}
	}

	auto FVulkanPipelineManager::FindGraphicsPipelineState(const FGraphicsPipelineStateKey& Key)
		-> FGraphicsPipelineStateRHIRef
	{
		auto Access = Device.AccessPipelineCacheStatistics();
		auto Live = GraphicsIndex->Find(Key);
		if (!Live || !Live->Generation) return {};
		++Access.Get().GraphicsPipelines.Hits;
		return Live;
	}
	auto FVulkanPipelineManager::FindComputePipelineState(const FComputePipelineStateKey& Key)
		-> FComputePipelineStateRHIRef
	{
		auto Access = Device.AccessPipelineCacheStatistics();
		return ComputePipelines.Find(Key, Access.Get().ComputePipelines);
	}
	auto FVulkanDevice::CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend
	{
		FRHIPipelineCompileBackend Backend;
		Backend.FindGraphics = [this](const FGraphicsPipelineStateKey& Key) {
			return GetPipelineManager().FindGraphicsPipelineState(Key);
		};
		Backend.CreateGraphics = [this](const FRHIGraphicsPipelineCreationInputs& Inputs,
			const FGraphicsPipelineStateKey& Key) -> FGraphicsPipelineStateRHIRef {
			auto& Manager = GetPipelineManager();
			return Manager.GetOrCreatePipeline(Manager.GraphicsPipelines, Key, Inputs.DebugName, Inputs.Initializer, Inputs.Purpose).State;
		};
		Backend.FindCompute = [this](const FComputePipelineStateKey& Key) {
			return GetPipelineManager().FindComputePipelineState(Key);
		};
		Backend.CreateCompute = [this](const FRHIComputePipelineCreationInputs& Inputs, const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef {
			return GetPipelineManager().GetOrCreateComputePipelineState(
				Inputs.Initializer, Key, Inputs.DebugName);
		};
		Backend.ReserveMetadata = [this](uint64 Bytes) { return ReserveCacheMetadata(Bytes); };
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
			auto& Key = *ValidationResult;
			auto& Manager = Device->GetPipelineManager();
			// Required synchronous creation is independent of optional precache admission.
			if constexpr (Graphics)
				return Manager.GetOrCreateGraphicsPipelineState(Initializer, std::move(Key), Name);
			else
				return Manager.GetOrCreateComputePipelineState(Initializer, std::move(Key), Name);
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
