#include "RDGBuilderInternal.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	using namespace RDGPrivate;

	auto FRDGBuilder::FState::RequiresTextureReadback(std::string_view Name) const -> bool
	{
		return std::ranges::any_of(TextureCaptures, [&](const FTextureCapture& Capture) {
			return Capture.Request.bReadback && Capture.Request.Name == Name;
		});
	}

	auto FRDGBuilder::RequestTextureCapture(FRDGTextureCaptureRequest Request) -> void
	{
		RequireBuilding();
		requiref(!State->bInCapturePass && !Request.Name.empty() && Request.CreateContentCapturePass,
			"Invalid or recursive texture capture request");
		Request.Name = State->Qualify(Request.Name);
		State->TextureCaptures.push_back({std::move(Request)});
	}

	auto FRDGBuilder::VisualizePassOutputs(uint32 PassIndex) -> void
	{
		const auto& Pass = *State->Passes[PassIndex];
		TGuardValue<bool> Guard(State->bInCapturePass, true);
		const auto CaptureOutput = [&](const FLoweredParameter& Use) {
			if (!IsWritableAccess(Use.Access) || !Use.StoresContents()) return;

			// A capture can append resources and passes. Only graph object pointers survive vector growth.
			const FRDGTextureParameter Source{State->Resources[Use.ResourceIndex].GraphTexture.get(), Use.TextureRange};
			for (auto& Capture : State->TextureCaptures)
			{
				const auto& Request = Capture.Request;
				if (Request.Name != State->Resources[Use.ResourceIndex].Name) continue;
				const uint32 WriteIndex = Capture.WriteCount++;
				if (!Request.WriteIndex || *Request.WriteIndex == WriteIndex)
					Request.CreateContentCapturePass(*this, Source, WriteIndex);
			}
		};
		EnumerateResources(Pass, ERDGResourceKind::Texture, CaptureOutput);
		for (const auto& [Primary, Secondary] : GetRasterAttachments(Pass))
		{
			CaptureOutput(Primary);
			if (Secondary.IsValid()) CaptureOutput(Secondary);
		}
	}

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
		const auto Traverse = [&](auto&& Self, const FShaderParametersMetadata& Type, const std::byte* Base,
			const std::string& Prefix) -> void {
			for (const auto& Member : Type.Members)
			{
				const bool bUniform = Member.Type == EShaderParameterType::GraphUniformBuffer;
				if (Member.Type == EShaderParameterType::RenderTargetBindingSlots)
				{
					const auto* Targets = reinterpret_cast<const FRenderTargetBindingSlots*>(Base + Member.Offset);
					for (uint32 Index = 0; Index < Targets->Output.size(); ++Index)
						Visit(Member, Index, &Targets->Output[Index], std::format("{}.Output[{}]", Prefix, Index));
					Visit(Member, 0, &Targets->DepthStencil, Prefix + ".DepthStencil");
					continue;
				}
				if (!bUniform && !Member.IsStruct() && !IsGraphTexture(Member.Type) && !IsGraphBuffer(Member.Type))
					continue;
				for (uint32 Slot = 0; Slot < Member.ArraySize; ++Slot)
				{
					auto Path = Prefix + "." + Member.Name;
					if (Member.ArraySize > 1) Path += std::format("[{}]", Slot);
					const auto* Data = Base ? Base + Member.Offset + Slot * Member.GetElementSize() : nullptr;
					if (bUniform || Member.IsStruct())
					{
						const auto* Nested = Member.StructMetadata;
						if (bUniform && Data)
						{
							const auto* Uniform = reinterpret_cast<const FRDGUniformBufferRef*>(Data)->GetUniformBuffer();
							if (Uniform) Nested = Uniform->Parameters.GetMetadata();
							Data = Uniform ? static_cast<const std::byte*>(Uniform->Parameters.GetContents()) : nullptr;
						}
						Self(Self, *Nested, Data, Path);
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
		// Reconstruct logical links only for capture. Scheduling uses the actual queue handoffs.
		std::vector<std::vector<uint32>> LastWriters(State->Resources.size());
		for (uint32 Index = 0; Index < State->Passes.size(); ++Index)
		{
			const auto& Pass = *State->Passes[Index];
			if (Retained[Index])
			{
				const auto& CompiledPass = State->Compiled->Passes[Result.Passes.size()];
				check(CompiledPass.DeclarationIndex == Index);
				Result.Passes.push_back({std::string(Pass.Event.GetName()), Pass.Type, Index, Pass.GetParameters().GetMetadata()->StructName,
					Pass.RequestedQueue, CompiledPass.Queue});
				for (uint32 Before : Pass.ExplicitDependencies)
					Result.Dependencies.push_back({Before, Index, std::nullopt});

				const auto First = Result.Dependencies.size();
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t Subresource, bool, auto*) {
					auto& Writers = LastWriters[Use.ResourceIndex];
					if (Writers.empty()) Writers.resize(State->Resources[Use.ResourceIndex].TrackingStates.size(), UINT32_MAX);
					auto& Writer = Writers[Subresource];
					if (Writer != UINT32_MAX)
					{
						const FRDGDependency Edge{Writer, Index, Use.ResourceIndex};
						if (!std::ranges::contains(std::span(Result.Dependencies).subspan(First), Edge))
							Result.Dependencies.push_back(Edge);
					}
					if (IsWritableAccess(Use.Access)) Writer = Use.bStore ? Index : UINT32_MAX;
					return true;
				});
			}
			EnumerateDiagnosticFields(Pass.GetParameters(),
				[&]<typename T>(const auto& Member, uint32 Slot, const T* Data, const std::string& Path) {
					FAttachmentAccess Uses;
					if constexpr (std::same_as<T, FRDGColorAttachmentBinding>)
						Uses = ResolveAttachment(*Data, Slot);
					else if constexpr (std::same_as<T, FRDGDepthStencilAttachmentBinding>)
						Uses = ResolveAttachment(*Data);
					else
						Uses.Primary = ResolveResource({Member, Member.Offset}, Pass.Type, Data);
					const bool bPresent = Uses.Primary.IsValid();
					const auto Capture = [&](const FLoweredParameter& Use, std::string FieldPath) {
						FRDGBufferInterval Range;
						if (bPresent && Use.Kind == ERDGResourceKind::Buffer)
						{
							if (const auto* Transfer = State->Passes[Index]->BufferTransfer)
								Range = {IsWritableAccess(Use.Access) ? Transfer->DestinationOffset : Transfer->SourceOffset, Transfer->NumBytes};
							else if (Use.BufferView) Range = Use.BufferView->GetRange();
							else Range.Size = State->Resources[Use.ResourceIndex].GraphBuffer->GetDesc().Size;
						}
						std::optional<ERHIBindingType> BindingType;
						if (Use.BufferView) BindingType = Use.BufferView->GetBindingType();
						else if (IsGraphView(Member.Type)) BindingType = GetBindingType(Member.Type);
						Result.Parameters.push_back({
							.PassDeclarationIndex = Index,
							.FieldPath = std::move(FieldPath),
							.Type = Member.Type,
							.ResourceKind = Use.Kind,
							.bPresent = bPresent,
							.ResourceId = Use.ResourceIndex,
							.Access = Use.Access,
							.TextureRange = Use.TextureRange,
							.BufferOffset = Range.Offset,
							.BufferSize = Range.Size,
							.bDiscard = Use.bDiscard,
							.ShaderBindingName = IsGraphView(Member.Type) ? Member.Name : "",
							.ShaderBindingType = BindingType,
							.LoadAction = Use.LoadAction,
							.StoreAction = Use.StoreAction});
					};
					Capture(Uses.Primary, Path);
					if (Uses.Secondary.IsValid())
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
			Capture.AllocationDisposition = !Resource.IsLive(Lifetime) ? "culled"
				: Resource.bExternal ? "external"
				: "pending";
		}
	}

	auto FRDGBuilder::GetTiming() const -> FRDGTiming
	{
		return {State->CompileMicroseconds, State->ExecuteMicroseconds};
	}

	auto FRDGBuilder::Capture() const -> FRDGCapture
	{
		requiref(Diagnostics, "RDG capture was not enabled. Call BeginCapture before declaring passes.");
		auto Result = *Diagnostics;
		Result.Timing = GetTiming();
		return Result;
	}
}
