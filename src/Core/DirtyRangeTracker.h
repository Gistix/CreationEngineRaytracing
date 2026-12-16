#pragma once

#include <atomic>
#include <bit>
#include <eastl/vector.h>
#include <mutex>

// CPU mirror of a GPU buffer with lock-free dirty bits, one per granule
class DirtyRangeTracker
{
public:
	using OffsetType = uint64_t;
	using SizeType = uint64_t;

	// granuleSize: bytes per dirty bit, the slot size by default
	DirtyRangeTracker(size_t slotSize, size_t slotCount, size_t granuleSize = 0)
		: m_SlotSize(slotSize)
		, m_Size(slotSize * slotCount)
		, m_GranuleSize(granuleSize ? granuleSize : slotSize)
	{
		m_Data.resize(m_Size);
		ResizeDirtyBits();
	}

	void Write(OffsetType offset, const void* data, size_t size)
	{
		if (size > m_SlotSize) {
			logger::critical("DirtyRangeTracker::Write - Data size ({}) exceeds slot size ({})", size, m_SlotSize);
			return;
		}

		if (offset + size > m_Size) {
			logger::critical("DirtyRangeTracker::Write - Data write out of bounds (offset={}, size={}, capacity={})",
				offset, size, m_Size);
			return;
		}

		if (size == 0 || std::memcmp(m_Data.data() + offset, data, size) == 0)
			return;

		std::memcpy(m_Data.data() + offset, data, size);

		const size_t lastGranule = (offset + size - 1) / m_GranuleSize;
		for (size_t granule = offset / m_GranuleSize; granule <= lastGranule; ++granule)
			MarkGranule(granule);
	}

	void* GetMirror() { return m_Data.data(); }
	const void* GetMirror() const { return m_Data.data(); }

	SizeType GetSlotSize() const { return m_SlotSize; }

	uint32_t GetIndexFromOffset(OffsetType offset) const
	{
		return static_cast<uint32_t>(offset / m_SlotSize);
	}

	SizeType GetCapacity() const { return m_Size; }

	void MarkAllDirty()
	{
		m_AllDirty.store(true, std::memory_order_relaxed);
	}

	// Returns and clears the merged dirty ranges
	eastl::vector<eastl::pair<OffsetType, OffsetType>> ConsumeDirtyRanges()
	{
		m_ConsumedRanges.clear();

		OffsetType rangeStart = 0;
		OffsetType rangeEnd = 0;

		for (size_t summaryIndex = 0; summaryIndex < m_SummaryWords.size(); ++summaryIndex) {
			uint64_t summary = std::atomic_ref(m_SummaryWords[summaryIndex]).exchange(0, std::memory_order_relaxed);

			while (summary) {
				const size_t wordIndex = summaryIndex * 64 + std::countr_zero(summary);
				summary &= summary - 1;

				uint64_t bits = std::atomic_ref(m_DirtyWords[wordIndex]).exchange(0, std::memory_order_relaxed);

				while (bits) {
					const size_t granule = wordIndex * 64 + std::countr_zero(bits);
					bits &= bits - 1;

					const OffsetType begin = granule * m_GranuleSize;
					const OffsetType end = std::min<OffsetType>(begin + m_GranuleSize, m_Size);

					if (rangeEnd != 0 && begin == rangeEnd) {
						rangeEnd = end;
					} else {
						if (rangeEnd != 0)
							m_ConsumedRanges.push_back({ rangeStart, rangeEnd - rangeStart });
						rangeStart = begin;
						rangeEnd = end;
					}
				}
			}
		}

		if (rangeEnd != 0)
			m_ConsumedRanges.push_back({ rangeStart, rangeEnd - rangeStart });

		if (m_AllDirty.exchange(false, std::memory_order_relaxed)) {
			m_ConsumedRanges.clear();
			m_ConsumedRanges.push_back({ 0, m_Size });
		}

		return m_ConsumedRanges;
	}

protected:
	// Call under m_Mutex after growing m_Size
	void ResizeDirtyBits()
	{
		const size_t granuleCount = (m_Size + m_GranuleSize - 1) / m_GranuleSize;
		const size_t wordCount = (granuleCount + 63) / 64;
		m_DirtyWords.resize(wordCount, 0);
		m_SummaryWords.resize((wordCount + 63) / 64, 0);
	}

	size_t m_SlotSize;
	size_t m_Size;
	eastl::vector<uint8_t> m_Data;
	mutable std::mutex m_Mutex;

private:
	void MarkGranule(size_t granule)
	{
		const size_t wordIndex = granule / 64;
		const uint64_t bit = 1ull << (granule % 64);

		// First bit in a word flags it in the summary
		const uint64_t previous = std::atomic_ref(m_DirtyWords[wordIndex]).fetch_or(bit, std::memory_order_relaxed);
		if (previous == 0)
			std::atomic_ref(m_SummaryWords[wordIndex / 64]).fetch_or(1ull << (wordIndex % 64), std::memory_order_relaxed);
	}

	size_t m_GranuleSize;
	eastl::vector<uint64_t> m_DirtyWords;
	eastl::vector<uint64_t> m_SummaryWords;
	std::atomic<bool> m_AllDirty = false;
	eastl::vector<eastl::pair<OffsetType, OffsetType>> m_ConsumedRanges;
};
