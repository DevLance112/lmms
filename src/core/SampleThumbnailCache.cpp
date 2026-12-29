/*
 * SampleThumbnailCache.cpp
 *
 * Copyright (c) 2026 Khoi Dau <casboi86@gmail.com>
 * Copyright (c) 2026 saker <sakertooth@gmail.com>
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "SampleThumbnailCache.h"

#include <new>
#include <utility>

namespace lmms {
namespace {

constexpr auto AggregationPerZoomStep = 4;
using Thumbnail = SampleThumbnailCache::Thumbnail;

auto samplePeak(const SampleBuffer& buffer, f_cnt_t frame) -> Thumbnail::Peak
{
	const auto value = buffer.data()[frame].average();
	return {value, value};
}

auto fullResolution(const SampleBuffer& buffer) -> Thumbnail
{
	Thumbnail result{buffer.size()};
	for (f_cnt_t i = 0; i < result.size(); ++i) { result[i] = samplePeak(buffer, i); }
	return result;
}

// Same bins as [floor(i * count / width), floor((i + 1) * count / width)).
// Carry the remainder forward to avoid overflow in the products on large files.
auto aggregate(f_cnt_t count, f_cnt_t width, const auto& peakAt) -> Thumbnail
{
	Thumbnail result{width};
	if (!width) { return result; }
	const auto stride = count / width;
	const auto remainder = count % width;
	f_cnt_t carry = 0;
	f_cnt_t cursor = 0;
	for (f_cnt_t i = 0; i < width; ++i)
	{
		auto end = cursor + stride;
		if (carry >= width - remainder)
		{
			carry -= width - remainder;
			++end;
		}
		else { carry += remainder; }
		for (; cursor < end; ++cursor) { result[i] += peakAt(cursor); }
	}
	return result;
}

} // namespace

SampleThumbnailCache::SampleThumbnailCache(const SampleBuffer& buffer)
{
	populate(buffer);
}

SampleThumbnailCache::SampleThumbnailCache(std::shared_ptr<const SampleBuffer> buffer)
	: m_source{std::move(buffer)}
{
	if (m_source) { populate(*m_source); }
}

void SampleThumbnailCache::populate(const SampleBuffer& buffer)
{
	if (buffer.empty()) { return; }
	m_sampleCount = buffer.size();

	if (m_source && m_sampleCount >= AggregationPerZoomStep)
	{
		// Compute the first reduction directly, without a transient peak pair per input frame.
		m_thumbnails.emplace_back(aggregate(m_sampleCount, m_sampleCount / AggregationPerZoomStep,
			[&buffer](f_cnt_t i) { return samplePeak(buffer, i); }));
	}
	else { m_thumbnails.emplace_back(fullResolution(buffer)); }

	// The thumbnails after it are increasingly compressed via the peaks being aggregated
	while (m_thumbnails.back().size() >= AggregationPerZoomStep)
	{
		auto thumbnail = m_thumbnails.back().compress(m_thumbnails.back().size() / AggregationPerZoomStep);
		m_thumbnails.emplace_back(std::move(thumbnail));
	}
}

auto SampleThumbnailCache::nearestThumbnailForWidth(f_cnt_t width) const -> const Thumbnail*
{
	if (m_thumbnails.empty()) { return nullptr; }
	assert(1 <= width && width <= m_sampleCount && "invalid width");

	if (width > m_thumbnails.front().size())
	{
		// Store separately so a zoom change never invalidates earlier thumbnail pointers.
		if (!m_source) { return &m_thumbnails.front(); }
		if (!m_fullResolution)
		{
			try { m_fullResolution.emplace(fullResolution(*m_source)); }
			catch (const std::bad_alloc&) { return &m_thumbnails.front(); }
		}
		return &*m_fullResolution;
	}

	// The thumbnails are in descending order, starting from the largest width to the smallest
	// We want to find the last element that is still greater than the requested width
	// This is the same as finding the first element smaller than the requested width and moving back one
	// If not found, then the requested width is smaller than (ordered after) all the others cached 
	const auto it = std::lower_bound(m_thumbnails.begin(), m_thumbnails.end(), width,
		[](const Thumbnail& thumbnail, f_cnt_t width) { return thumbnail.size() > width; });

	// Check if the one we found is equal before moving back
	if (it != m_thumbnails.end() && it->size() == width) { return &*it; }

	// Move back by one to get the nearest larger thumbnail
	return &*std::prev(it);
}

auto SampleThumbnailCache::Thumbnail::compress(f_cnt_t outputWidth) const -> Thumbnail
{
	assert(outputWidth <= size() && "output width cannot be greater than this thumbnail's width");

	return aggregate(size(), outputWidth, [this](f_cnt_t i) { return m_peaks[i]; });
}

} // namespace lmms
