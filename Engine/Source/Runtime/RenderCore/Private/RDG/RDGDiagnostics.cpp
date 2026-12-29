#include "RDGBuilderInternal.h"

namespace Durin
{
	using namespace RDGPrivate;

	void FRDGBuilder::BeginCapture()
	{
		RequireBuilding();
		requiref(State->Passes.empty() && !Diagnostics, "BeginCapture must be called once before the first RDG pass.");
		Diagnostics = std::make_unique<FRDGCapture>();
	}

	// Capture and validation errors need declaration order and paths, including absent array slots.
	template<typename F>
	static void EnumerateDiagnosticFields(const FRDGParameterStruct& Parameters, F&& Visit)
	{
		const auto Traverse = [&](auto&& Self, const FRDGParametersMetadata& Type, const std::byte* Base,
			const std::string& Prefix) -> void {
			for (const auto& Member : Type.Members)
			{
				using enum ERDGParameterMemberKind;
				if (IsRDGNonResource(Member.Kind)) continue;
				for (uint32 Slot = 0; Slot < Member.ArraySize; ++Slot)
				{
					auto Path = Prefix + "." + Member.Name;
					if (Member.ArraySize > 1) Path += std::format("[{}]", Slot);
					const auto* Data = Base ? Base + Member.Offset + Slot * Member.ElementSize : nullptr;
					if (Member.Kind == Nested || Member.Kind == UniformBuffer)
					{
						if (Data && Member.Kind == UniformBuffer) Data = static_cast<const std::byte*>(reinterpret_cast<const FRDGUniformBufferRef*>(Data)->GetContents());
						Self(Self, *Member.NestedParameters, Data, Path);
						continue;
					}
					Visit(Member, Slot, Data, Path);
				}
			}
		};
		Traverse(Traverse, *Parameters.GetMetadata(), static_cast<const std::byte*>(Parameters.GetContents()),
			Parameters.GetMetadata()->StructName);
	}

	auto RDGPrivate::GetFieldPath(const FRDGPass& Pass, const void* Address) -> std::string
	{
		if (Pass.IsSentinel()) return "Export";
		std::string Result;
		EnumerateDiagnosticFields(Pass.GetParameters(), [&](const auto&, uint32, const void* Data, const std::string& Path) {
			if (Data == Address && Result.empty()) Result = Path;
		});
		return Result;
	}

	void FRDGBuilder::CollectDiagnostics(const std::vector<bool>& Retained)
	{
		auto& Result = *Diagnostics;
		Result.DeclaredPasses = static_cast<uint32>(State->Passes.size());
		for (uint32 Index = 0; Index < State->Passes.size(); ++Index)
		{
			const auto& Pass = *State->Passes[Index];
			if (Retained[Index])
			{
				Result.Passes.push_back({std::string(Pass.Event.GetName()), Pass.Type, Index, Pass.GetParameters().GetMetadata()->StructName,
					Pass.RequestedQueue, State->Compiled->Queues.Resolve(Pass.RequestedQueue)});
				for (const auto& Producer : Pass.Producers)
					Result.Dependencies.push_back({Producer.PassIndex, Index,
						Producer.IsExplicit() ? std::nullopt : std::optional{State->Resources[Producer.ResourceIndex].Name}});
			}
			EnumerateDiagnosticFields(Pass.GetParameters(),
				[&](const auto& Member, uint32 Slot, const void* Data, const std::string& Path) {
					FAttachmentAccess Uses;
					if (Data)
					{
						if (Member.Kind == ERDGParameterMemberKind::ColorAttachmentBinding
							|| Member.Kind == ERDGParameterMemberKind::DepthStencilAttachmentBinding)
							Uses = ResolveAttachment(Member, Data, Slot);
						else Uses.Primary = ResolveResource(Member, Pass.Type, Data);
					}
					const bool bPresent = Uses.Primary.Member != nullptr;
					if (!bPresent) Uses.Primary = MakeParameterUse(Member, Pass.Type);
					const auto Capture = [&](const FLoweredParameter& Use, std::string FieldPath) {
						FRDGBufferInterval Range;
						if (bPresent && Use.Kind == ERDGResourceKind::Buffer)
						{
							if (const auto* Transfer = State->Passes[Index]->BufferTransfer)
								Range = {Use.Use == ERDGUse::Read ? Transfer->SourceOffset : Transfer->DestinationOffset, Transfer->NumBytes};
							else if (Use.BufferView) Range = Use.BufferView->GetRange();
							else Range.Size = State->Resources[Use.ResourceIndex].GraphBuffer->GetDesc().Size;
						}
						std::optional<ERHIBindingType> BindingType;
						if (Use.BufferView) BindingType = Use.BufferView->GetBindingType();
						else if (Member.Kind == ERDGParameterMemberKind::TextureSRV) BindingType = ERHIBindingType::Texture;
						else if (Member.Kind == ERDGParameterMemberKind::TextureUAV) BindingType = ERHIBindingType::StorageImage;
						Result.Parameters.push_back({
							.PassDeclarationIndex = Index,
							.FieldPath = std::move(FieldPath),
							.Kind = Member.Kind,
							.ResourceKind = Use.Kind,
							.bPresent = bPresent,
							.ResourceId = bPresent ? Use.ResourceIndex : std::numeric_limits<uint32>::max(),
							.Use = Use.Use,
							.Access = Use.Access,
							.TextureRange = Use.TextureRange,
							.BufferOffset = Range.Offset,
							.BufferSize = Range.Size,
							.bDiscard = Use.bDiscard,
							.bStore = Use.bStore,
							.bPassManagedTransition = Use.bPassManagedTransition,
							.ResultAccess = Use.ResultAccess,
							.ShaderBindingName = IsRDGShaderView(Member.Kind) ? Member.Name : "",
							.ShaderBindingType = BindingType,
							.LoadAction = Use.LoadAction,
							.StoreAction = Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare});
					};
					Capture(Uses.Primary, Path);
					if (Uses.Secondary.Member)
						Capture(Uses.Secondary, Path + (Uses.Secondary.ColorSlot == UINT32_MAX ? ".Stencil" : ".Resolve"));
				});
		}
		for (uint32 Index = 0; Index < State->Resources.size(); ++Index)
		{
			const auto& Resource = State->Resources[Index];
			const auto& Lifetime = State->Compiled->ResourceLifetimes[Index];
			Result.Resources.push_back({Index, Resource.Name, Resource.Kind, Resource.bExternal});
			auto& Capture = Result.Resources.back();
			if (Resource.GraphTexture)
			{
				Capture.TextureFormat = Resource.GraphTexture->Desc.Format;
				Capture.TextureExtent = Resource.GraphTexture->Desc.Extent;
				Capture.TextureArraySize = Resource.GraphTexture->Desc.ArraySize;
				Capture.TextureMips = Resource.GraphTexture->Desc.NumMips;
			}
			if (Resource.GraphBuffer)
			{
				Capture.BufferSize = Resource.GraphBuffer->GetDesc().Size;
				Capture.BufferStride = Resource.GraphBuffer->GetDesc().Stride;
			}
			Capture.AllocationDisposition = Lifetime.IsCulled() ? "culled"
				: Resource.bExternal ? "external"
				: "pending";
		}
	}

	auto FRDGBuilder::GetTiming() const -> FRDGTiming
	{
		return {State->CompileMicroseconds, State->Execution.Microseconds};
	}

	auto FRDGBuilder::Capture() const -> FRDGCapture
	{
		requiref(Diagnostics, "RDG capture was not enabled. Call BeginCapture before declaring passes.");
		auto Result = *Diagnostics;
		Result.Timing = GetTiming();
		return Result;
	}
}
