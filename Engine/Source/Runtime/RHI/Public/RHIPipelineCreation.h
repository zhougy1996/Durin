#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"

namespace Durin
{
	// Load/store and clear values belong to the encoder. Only valid layouts can match.
	inline auto IsGraphicsPipelineCompatibleWithPass(const FGraphicsPipelineStateKey& Key,
		const FRHIRenderTargetLayout& Layout) -> bool
	{
		if (!Layout.IsValid()) return false;
		const auto Samples = Layout.NumColorRenderTargets
			? Layout.ColorAttachments[0].RenderTarget.NumSamples : Layout.DepthStencilAttachment.NumSamples;
		return Key.MultisampleState.RasterSamples == Samples && Key.RenderTargets == FGraphicsPipelineRenderTargets(Layout);
	}

	class FRHIPipelineStateCache;
	// Monotonic shared-work priority; an executing native compile is not preempted.
	enum class EPSOPrecachePriority : uint8 { Low, Medium, High, Highest, Num, NotSet = Num };
	// Initializers borrow shader and declaration pointers. A collected description
	// and a queued compile both have to outlive the objects that supplied them.
	struct FRHIOwnedGraphicsPipelineInitializer
	{
		explicit FRHIOwnedGraphicsPipelineInitializer(FGraphicsPipelineStateInitializer Value = {})
			: Initializer(std::move(Value)), VertexShader(Initializer.BoundShaders.VertexShader),
			FragmentShader(Initializer.BoundShaders.FragmentShader), VertexDeclaration(Initializer.VertexDeclaration) {}
		FGraphicsPipelineStateInitializer Initializer;
		FShaderRHIRef VertexShader, FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
	};

	struct FRHIOwnedComputePipelineInitializer
	{
		explicit FRHIOwnedComputePipelineInitializer(FComputePipelineStateInitializer Value)
			: Initializer(std::move(Value)), Shader(Initializer.ComputeShader) {}
		FComputePipelineStateInitializer Initializer;
		FShaderRHIRef Shader;
	};

	enum class EGraphicsPipelinePurpose : uint8 { Runtime, Precache, RetainedPrecache };

	struct FRHIGraphicsPipelineCreationInputs : FRHIOwnedGraphicsPipelineInitializer
	{
		FRHIGraphicsPipelineCreationInputs(const FGraphicsPipelineStateInitializer& Value, std::string_view Name,
			EGraphicsPipelinePurpose InPurpose = EGraphicsPipelinePurpose::Runtime)
			: FRHIOwnedGraphicsPipelineInitializer(Value), Purpose(InPurpose), DebugName(Name) {}
		const EGraphicsPipelinePurpose Purpose;
		const std::string DebugName;
	};

	struct FRHIComputePipelineCreationInputs : FRHIOwnedComputePipelineInitializer
	{
		FRHIComputePipelineCreationInputs(const FComputePipelineStateInitializer& Value, std::string_view Name)
			: FRHIOwnedComputePipelineInitializer(Value), DebugName(Name) {}
		const std::string DebugName;
	};

	// Failed means compilation returned no usable pipeline.
	enum class ERHIPipelineState : uint8 { Pending, Ready, Failed, Canceled };

	// Read-only shared outcome metadata. Retains no native pipeline or completion task.
	class RHI_API FRHIPipelineStateObservation
	{
	public:
		FRHIPipelineStateObservation() = default;
		explicit operator bool() const { return Outcome != nullptr; }
		auto operator==(const FRHIPipelineStateObservation&) const -> bool = default;
		auto GetState() const -> ERHIPipelineState;
		auto Wait() const -> ERHIPipelineState;
	private:
		explicit FRHIPipelineStateObservation(std::shared_ptr<const std::atomic<ERHIPipelineState>> InOutcome)
			: Outcome(std::move(InOutcome)) {}
		std::shared_ptr<const std::atomic<ERHIPipelineState>> Outcome;
		friend class FPipelineCompilation;
	};

	struct FRHIPipelineCompileBackend
	{
		std::function<FGraphicsPipelineStateRHIRef(const FGraphicsPipelineStateKey&)> FindGraphics;
		std::function<FComputePipelineStateRHIRef(const FComputePipelineStateKey&)> FindCompute;
		std::function<FGraphicsPipelineStateRHIRef(const FRHIGraphicsPipelineCreationInputs&,
			const FGraphicsPipelineStateKey&)> CreateGraphics;
		std::function<FComputePipelineStateRHIRef(const FRHIComputePipelineCreationInputs&, const FComputePipelineStateKey&)> CreateCompute;
	};
}
