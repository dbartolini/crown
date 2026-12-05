/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "core/error/error.inl"
#include "core/memory/allocator.h"
#include "core/memory/types.h"
#include <new>
#include <string.h> // memcpy

namespace crown
{
namespace memory
{
	/// Returns the pointer @a p aligned to the desired @a align byte
	inline void *align_top(const void *p, u32 align)
	{
		CE_ENSURE(is_power_of_2(align));

		const uintptr_t mask = align - 1;
		uintptr_t ptr = (uintptr_t)p;
		ptr = (ptr + mask) & ~mask;
		return (void *)ptr;
	}

	// Lay out a cache-aligned column. Pass NULL to measure the buffer before allocating it.
	template<typename T>
	inline void grow_column(T *&column, u32 &offset, u8 *buffer, u32 old_count, u32 count)
	{
		if (buffer != NULL) {
			T *dst = (T *)(buffer + offset);
			if (old_count != 0)
				memcpy(dst, column, old_count * sizeof(T));
			column = dst;
		}

		offset += (count * sizeof(T) + CROWN_CACHE_LINE_SIZE - 1) & ~(CROWN_CACHE_LINE_SIZE - 1);
	}

	/// Respects standard behaviour when calling on NULL @a ptr
	template<typename T>
	inline void call_destructor_and_deallocate(Allocator &a, T *ptr)
	{
		if (!ptr)
			return;

		ptr->~T();
		a.deallocate(ptr);
	}

} // namespace memory

/// Convert integer to type.
template<int v>
struct Int2Type { enum { value = v }; };

template<typename T>
inline T &construct(void *p, Allocator &a, Int2Type<true>)
{
	return *(T *)new (p) T(a);
}

template<typename T>
inline T &construct(void *p, Allocator & /*a*/, Int2Type<false>)
{
	return *(T *)new (p) T();
}

template<typename T>
inline T &construct(void *p, Allocator &a)
{
	return construct<T>(p, a, IS_ALLOCATOR_AWARE_TYPE(T)());
}

} // namespace crown

/// Allocates memory with @a allocator for the specified @a T type
/// and calls constructor on it.
/// @note
/// @a allocator must be a reference to an existing allocator.
#define CE_NEW(allocator, T) new ((allocator).allocate(sizeof(T), alignof(T))) T

/// Calls destructor on @a ptr and deallocates memory using the
/// specified @a allocator.
/// @note
/// @a allocator must be a reference to an existing allocator.
#define CE_DELETE(allocator, ptr) crown::memory::call_destructor_and_deallocate(allocator, ptr)
