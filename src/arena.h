#pragma once
/*
 * Copyright 2018-present Amazon.com, Inc. or its affiliates. All Rights Reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License").
 * You may not use this file except in compliance with the License.
 * A copy of the License is located at
 *
 *  http://aws.amazon.com/apache2.0
 *
 * or in the "license" file accompanying this file. This file is distributed
 * on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either
 * express or implied. See the License for the specific language governing
 * permissions and limitations under the License.
 */

#include "aws/lambda-runtime/outcome.h"
#include "aws/lambda-runtime/runtime.h" // no_result

#include <sys/mman.h>

#include <cstddef>

namespace aws {
namespace lambda_runtime {

// A bump allocator over one region of address space, reserved up front.
// The runtime receives each invocation into it and resets it before the next one.
// Only the pages that are touched count against the function's memory.
class arena {
public:
    // Reserves `capacity` bytes of address space. Fails if it cannot be reserved.
    // mmap and munmap round the length up to whole pages themselves.
    static outcome<arena, no_result> create(size_t capacity)
    {
        void* p = mmap(nullptr, capacity, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            return no_result{};
        }
        return arena(static_cast<char*>(p), capacity);
    }

    ~arena()
    {
        if (m_base) {
            munmap(m_base, m_capacity);
        }
    }

    // Moving is only for outcome, which holds the arena by value. The moved-from arena owns nothing.
    arena(arena&& other) noexcept
        : m_base(other.m_base), m_capacity(other.m_capacity), m_offset(other.m_offset), m_last(other.m_last)
    {
        other.m_base = nullptr;
        other.m_capacity = 0;
        other.m_offset = 0;
        other.m_last = 0;
    }

    arena(arena const&) = delete;
    arena& operator=(arena const&) = delete;
    arena& operator=(arena&&) = delete;

    size_t capacity() const { return m_capacity; }

    // Returns nullptr when the arena is full.
    void* allocate(size_t n, size_t align = alignof(std::max_align_t))
    {
        size_t const start = (m_offset + align - 1) & ~(align - 1);
        if (start > m_capacity || n > m_capacity - start) {
            return nullptr;
        }
        m_last = start;
        m_offset = start + n;
        return m_base + start;
    }

    // Grows the most recent allocation in place to new_n bytes.
    // Returns false if `p` is not the most recent allocation or the arena is full.
    // If the allocation already holds new_n bytes, does nothing and returns true. Never shrinking keeps m_offset
    // at the furthest byte handed out since the last reset, which reset relies on.
    bool try_extend(void* p, size_t new_n)
    {
        if (static_cast<char*>(p) != m_base + m_last) {
            return false;
        }
        if (new_n <= m_offset - m_last) {
            return true;
        }
        if (new_n > m_capacity - m_last) {
            return false;
        }
        m_offset = m_last + new_n;
        return true;
    }

    // Frees everything for the next invocation.
    //
    // Every page an invocation wrote to stays resident after it is freed, and counts against the function's
    // memory, which the handler shares. The first keep_bytes stay resident: most invocations fit in them and
    // reuse those pages without page faults. Pages above keep_bytes go back to the OS (MADV_DONTNEED), so one
    // large invocation does not take that memory away from the handler for the rest of the process's life.
    //
    // Every reset returns the pages above keep_bytes, so the only ones resident now were handed out since the
    // last reset, and those all lie below m_offset.
    void reset()
    {
        // madvise needs a page-aligned start address. mmap returned m_base page-aligned, and keep_bytes is a
        // multiple of every page size (static_assert below), so m_base + keep_bytes is aligned too.
        if (m_offset > keep_bytes) {
            madvise(m_base + keep_bytes, m_offset - keep_bytes, MADV_DONTNEED);
        }
        m_offset = 0;
        m_last = 0;
    }

    // The arena holds only the request payload, which Lambda caps at 6 MB. So today every request fits in
    // keep_bytes and reset never calls madvise. The trim starts to matter if the arena ever holds more,
    // such as the response, which can be larger when it is streamed.
    static constexpr size_t keep_bytes = 8u << 20;
    static_assert(keep_bytes % (64u << 10) == 0, "keep_bytes must be a multiple of the largest page size, 64 KiB");

private:
    arena(char* base, size_t capacity) : m_base(base), m_capacity(capacity) {}

    char* m_base = nullptr;
    size_t m_capacity = 0;
    size_t m_offset = 0;
    size_t m_last = 0; // start of the most recent allocation
};

} // namespace lambda_runtime
} // namespace aws
