#include <gtest/gtest.h>
#include "arena.h"

#include <cstdint>
#include <cstring>

using aws::lambda_runtime::arena;

TEST(Arena, reserves_and_allocates)
{
    auto made = arena::create(1 << 20);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    EXPECT_GE(a.capacity(), size_t(1 << 20));

    char* p = static_cast<char*>(a.allocate(100, 1));
    ASSERT_NE(nullptr, p);
    memset(p, 'x', 100);
    char* q = static_cast<char*>(a.allocate(100, 1));
    EXPECT_EQ(p + 100, q);
}

TEST(Arena, aligns_allocations)
{
    auto made = arena::create(1 << 20);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    a.allocate(1, 1);
    void* p = a.allocate(8, 16);
    EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(p) % 16);
}

TEST(Arena, returns_null_when_full)
{
    auto made = arena::create(1 << 16);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    EXPECT_NE(nullptr, a.allocate(a.capacity(), 1));
    EXPECT_EQ(nullptr, a.allocate(1, 1));
}

TEST(Arena, extends_only_the_last_allocation)
{
    auto made = arena::create(1 << 20);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    char* first = static_cast<char*>(a.allocate(10, 1));
    EXPECT_TRUE(a.try_extend(first, 20));
    char* second = static_cast<char*>(a.allocate(10, 1));
    EXPECT_EQ(first + 20, second); // the extension moved the end
    EXPECT_FALSE(a.try_extend(first, 30));
    EXPECT_TRUE(a.try_extend(second, 30));
    EXPECT_FALSE(a.try_extend(second, a.capacity()));
}

TEST(Arena, extend_never_shrinks)
{
    auto made = arena::create(1 << 20);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    char* first = static_cast<char*>(a.allocate(20, 1));
    EXPECT_TRUE(a.try_extend(first, 20)); // same size: nothing to do
    EXPECT_TRUE(a.try_extend(first, 5));  // smaller: nothing to do
    char* second = static_cast<char*>(a.allocate(1, 1));
    EXPECT_EQ(first + 20, second); // the end did not move back
}

TEST(Arena, reset_starts_over)
{
    auto made = arena::create(32 << 20);
    ASSERT_TRUE(made.is_success());
    arena a = std::move(made).get_result();
    char* p = static_cast<char*>(a.allocate(16 << 20, 1));
    ASSERT_NE(nullptr, p);
    memset(p, 'x', 16 << 20); // touch pages above keep_bytes, which reset hands back
    a.reset();
    char* q = static_cast<char*>(a.allocate(16 << 20, 1));
    EXPECT_EQ(p, q);
    memset(q, 'y', 16 << 20); // still writable after the pages were returned
    EXPECT_EQ('y', q[(16 << 20) - 1]);
}

TEST(Arena, create_fails_when_the_reservation_fails)
{
    EXPECT_FALSE(arena::create(SIZE_MAX - 4096 * 4).is_success());
}

TEST(Arena, a_moved_arena_keeps_its_memory)
{
    auto made = arena::create(1 << 20);
    ASSERT_TRUE(made.is_success());
    arena first = std::move(made).get_result();
    char* p = static_cast<char*>(first.allocate(10, 1));
    arena moved(std::move(first));
    char* q = static_cast<char*>(moved.allocate(10, 1));
    EXPECT_EQ(p + 10, q); // the offset came along
    memset(p, 'x', 20);   // still mapped: the moved-from arena did not unmap it
}
