/*
 * A byte ring for one writer thread and one reader thread, without locks.
 * Each side keeps its own offset; the only shared state is the fill count,
 * which the writer raises and the reader lowers atomically.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#pragma once
#ifndef __UAC2RING_H__
#define __UAC2RING_H__

#include <windows.h>
#include <string.h>
#include <vector>

namespace uac2 {

class ByteRing
{
public:
	ByteRing() : m_writeAt(0), m_readAt(0), m_used(0) {}

	// Not thread-safe: call while neither side is running.
	void Resize(size_t capacity) { m_buf.assign(capacity, 0); Reset(); }
	void Reset() { m_writeAt = 0; m_readAt = 0; m_used = 0; }
	size_t Capacity() const { return m_buf.size(); }

	size_t Used() const { return (size_t)InterlockedCompareExchange(const_cast<volatile LONG*>(&m_used), 0, 0); }
	size_t Free() const { return Capacity() - Used(); }

	// Writer side. Writes at most Free() bytes; returns how many were written.
	size_t Write(const void* src, size_t len)
	{
		size_t n = len < Free() ? len : Free();
		size_t first = n < m_buf.size() - m_writeAt ? n : m_buf.size() - m_writeAt;
		if (first)
			memcpy(&m_buf[m_writeAt], src, first);
		if (n > first)
			memcpy(&m_buf[0], (const char*)src + first, n - first);
		m_writeAt = (m_writeAt + n) % m_buf.size();
		InterlockedExchangeAdd(&m_used, (LONG)n);   // full barrier: the data is visible before the count
		return n;
	}

	// Reader side. Reads at most Used() bytes; returns how many were read.
	size_t Read(void* dst, size_t len)
	{
		size_t n = len < Used() ? len : Used();
		size_t first = n < m_buf.size() - m_readAt ? n : m_buf.size() - m_readAt;
		if (first)
			memcpy(dst, &m_buf[m_readAt], first);
		if (n > first)
			memcpy((char*)dst + first, &m_buf[0], n - first);
		m_readAt = (m_readAt + n) % m_buf.size();
		InterlockedExchangeAdd(&m_used, -(LONG)n);
		return n;
	}

private:
	std::vector<unsigned char> m_buf;
	size_t m_writeAt;      // writer only
	size_t m_readAt;       // reader only
	volatile LONG m_used;  // shared
	ByteRing(const ByteRing&);
	ByteRing& operator=(const ByteRing&);
};

} // namespace uac2

#endif // __UAC2RING_H__
