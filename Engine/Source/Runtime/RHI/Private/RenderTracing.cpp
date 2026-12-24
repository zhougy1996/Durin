#include "RenderTracingPrivate.h"

#if !DURIN_BUILD_SHIPPING
namespace Durin::RenderTracing
{
	std::atomic<uint8> Channels = 0;

	namespace
	{
		struct alignas(64) FStream
		{
			std::vector<char> Buffer;
			uint32 Used = 0;
			uint32 Lost = 0;
		};

		// All host transitions happen after draining producers. Slots are never
		// shared. A TLS token can survive teardown without pointing into the host.
		uint64 Generation = 0;

		void Put(char*& Out, uint64 Value, unsigned Bytes)
		{
			for (unsigned I = 0; I < Bytes; ++I)
			{
				*Out++ = static_cast<char>(Value & 255);
				Value >>= 8;
			}
		}

		void WriteInt(std::ostream& Out, uint64 Value, unsigned Bytes)
		{
			char Buffer[8];
			auto* Dest = Buffer;
			Put(Dest, Value, Bytes);
			Out.write(Buffer, Bytes);
		}
	}

	struct FCapture::FData
	{
		std::vector<FStream> Streams;
		std::atomic<uint32> Next = 0;
		std::atomic<uint64> Unassigned = 0;
		uint64 Call = 0;
		uint8 Mask = 0;
	};

	struct FWriter
	{
		static inline FCapture::FData* Current = nullptr;

		static auto Claim() -> FStream*
		{
			static thread_local uint64 Seen = 0;
			static thread_local uint32 Slot = 0;
			if (Seen != Generation)
			{
				Seen = Generation;
				Slot = Current->Next.fetch_add(1, std::memory_order_relaxed);
			}
			if (Slot < Current->Streams.size()) return &Current->Streams[Slot];
			Current->Unassigned.fetch_add(1, std::memory_order_relaxed);
			return nullptr;
		}
	};

	FCapture::FCapture(uint32 Threads, uint32 BytesPerThread) : Data(std::make_unique<FData>())
	{
		require(Threads && BytesPerThread);
		Data->Streams.resize(Threads);
		for (auto& Stream : Data->Streams) Stream.Buffer.resize(BytesPerThread);
	}

	FCapture::~FCapture() { Stop(); }

	auto FCapture::Start(uint64 Call, EChannel Mask) -> bool
	{
		if (FWriter::Current || static_cast<uint8>(Mask) > static_cast<uint8>(EChannel::All)) return false;
		for (auto& Stream : Data->Streams) Stream.Used = Stream.Lost = 0;
		Data->Call = Call;
		Data->Mask = static_cast<uint8>(Mask);
		Data->Next = 0;
		Data->Unassigned = 0;
		++Generation;
		FWriter::Current = Data.get();
		Channels.store(Data->Mask, std::memory_order_release);
		return true;
	}

	void FCapture::Stop()
	{
		if (FWriter::Current != Data.get()) return;
		Channels.store(0, std::memory_order_release);
		FWriter::Current = nullptr;
	}

	auto FCapture::Dropped() const -> uint64
	{
		require(FWriter::Current != Data.get());
		uint64 Count = Data->Unassigned.load();
		for (const auto& Stream : Data->Streams) Count += Stream.Lost;
		return Count;
	}

	auto FCapture::Write(std::ostream& Out) const -> bool
	{
		if (FWriter::Current == Data.get()) return false;
		const auto Count = std::min<size_t>(Data->Next.load(), Data->Streams.size());
		Out.write("DRT1", 4);
		WriteInt(Out, Data->Mask, 1);
		WriteInt(Out, Data->Call, 8);
		WriteInt(Out, Dropped(), 8);
		WriteInt(Out, Count, 4);
		for (size_t I = 0; I < Count; ++I)
		{
			const auto& Stream = Data->Streams[I];
			WriteInt(Out, Stream.Used, 4);
			Out.write(Stream.Buffer.data(), Stream.Used);
		}
		return Out.good();
	}

	auto NewId() -> uint64
	{
		// Reserve IDs in blocks. List storage may predate or outlive a capture.
		static std::atomic<uint64> NextBlock = 1;
		static thread_local uint64 Next = 0, Limit = 0;
		if (Next == Limit)
		{
			Next = NextBlock.fetch_add(1024, std::memory_order_relaxed);
			Limit = Next + 1024;
		}
		return Next++;
	}

	void Emit(EEvent Tag, std::initializer_list<uint64> Fields, std::string_view Label)
	{
		if (!FWriter::Current) return;
		auto* Stream = FWriter::Claim();
		if (!Stream) return;
		const auto Length = std::min<size_t>(Label.size(), 128);
		const auto Bytes = 11 + 8 * Fields.size() + Length;
		if (Bytes > Stream->Buffer.size() - Stream->Used)
		{
			++Stream->Lost;
			return;
		}
		// Slot and sequence are implicit in the stream and record order.
		const auto Time = std::chrono::steady_clock::now().time_since_epoch();
		auto* Dest = Stream->Buffer.data() + Stream->Used;
		Put(Dest, std::chrono::duration_cast<std::chrono::nanoseconds>(Time).count(), 8);
		Put(Dest, static_cast<uint8>(Tag), 1);
		Put(Dest, Fields.size(), 1);
		Put(Dest, Length, 1);
		for (auto Value : Fields) Put(Dest, Value, 8);
		if (Length) std::memcpy(Dest, Label.data(), Length);
		Stream->Used += static_cast<uint32>(Bytes);
	}

	void BeginGraph(uint64 Graph) { Emit(EEvent::Graph, {Graph}); }
	void EndPass(uint64 Graph, uint32 Index) { Emit(EEvent::PassEnd, {Graph, Index}); }
	void NativeQueueDepth(uint32 Queue, uint64 Depth, bool Abandoned)
	{
		Emit(EEvent::NativeQueueDepth, {Queue, Depth, static_cast<uint64>(Abandoned)});
	}

	void NativeSubmit(uint32 Payloads) { Emit(EEvent::NativeSubmit, {Payloads}); }
}
#endif
