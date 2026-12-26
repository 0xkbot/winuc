#include "backend/runtime/wow64/memory/region.h"
#include <stdio.h>
#include <stdlib.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/memory/region.h"

#define EXPECT(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

/**
 * @brief 逐项断言 region 的地址、长度及三种执行权限视图。
 * @param actual 按地址排列的实际记录数组。
 * @param count 实际记录数。
 * @param expected 同一顺序下预期的记录数组。
 * @param expected_count 预期记录数。
 */
static void expect_blocks(const region_info_t * actual, uint64_t count,
    const region_info_t * expected, uint64_t expected_count)
{
    EXPECT(count == expected_count);
    for (uint64_t i = 0; i < count; ++i) {
        EXPECT(actual[i].base == expected[i].base);
        EXPECT(actual[i].size == expected[i].size);
        EXPECT(actual[i].current_x == expected[i].current_x);
        EXPECT(actual[i].allocation_x == expected[i].allocation_x);
        EXPECT(actual[i].host_x == expected[i].host_x);
    }
}

/**
 * @brief 取得指定范围的 region 快照，断言结果后释放快照。
 * @param include_high 为真时枚举低表和高表，否则只枚举低表。
 * @param expected 预期的 region 记录数组。
 * @param expected_count 预期记录数，为零时可传空数组指针。
 */
static void expect_snapshot(bool include_high, const region_info_t * expected, uint64_t expected_count)
{
    uint64_t count = 0;
    region_info_t * snapshot = wow64_amd64_region_snapshot(include_high, &count);
    expect_blocks(snapshot, count, expected, expected_count);
    common_free(snapshot);
}

/**
 * @brief 断言查询起点所在访问段的长度、受管归属和执行权限。
 * @param start 查询的 GUEST 起始地址。
 * @param size 查询范围的字节数。
 * @param length 预期返回的首段字节数。
 * @param managed 预期的受管归属。
 * @param x 预期的当前执行权限。
 */
static void expect_segment(gaddr_t start, uint64_t size, uint64_t length, bool managed, region_execute_t x)
{
    bool found = false;
    region_execute_t current_x = REGION_EXECUTE_NONE;
    EXPECT(wow64_amd64_region_access_segment(start, size, &found, &current_x) == length);
    EXPECT(found == managed);
    EXPECT(current_x == x);
}

/** @brief 用数值地址运行跨 4 GiB 的 region 登记、查询与快照回归。 */
int main(void)
{
    const gaddr_t boundary = UINT64_C(1) << 32;
    const uint64_t page = 0x1000;
    const gaddr_t base = boundary - 2 * page;
    const region_info_t halves[] = {
        {base, 2 * page, true, true, false},
        {boundary, 2 * page, true, true, false},
    };
    region_info_t block = {0};
    gaddr_t stop = 0;
    common_init();
    trace_init();
    region_init();
    wow64_amd64_region_init();

    /* 地址仅作为元数据。低表的末尾缺口和命中段均止于 4 GiB。 */
    expect_segment(boundary - 1, 2, 1, false, false);
    EXPECT(!wow64_amd64_region_lookup_span(boundary - page, boundary + page, &block, &stop));
    EXPECT(stop == boundary);
    wow64_amd64_region_add(boundary, 2 * page, true);
    expect_snapshot(false, NULL, 0);
    expect_snapshot(true, &halves[1], 1);
    EXPECT(!region_lookup(boundary, &block));
    wow64_amd64_region_add(base, 2 * page, true);
    EXPECT(!wow64_amd64_region_lookup_span(base - 4 * page, boundary, &block, &stop));
    EXPECT(stop == base);
    EXPECT(wow64_amd64_region_lookup_span(base + 1, boundary + page, &block, &stop));
    EXPECT(stop == boundary);
    expect_blocks(&block, 1, &halves[0], 1);
    EXPECT(wow64_amd64_region_lookup_span(boundary, boundary + page, &block, &stop));
    EXPECT(stop == boundary + page);
    expect_blocks(&block, 1, &halves[1], 1);
    const gaddr_t edge = base - page + 3;
    wow64_amd64_region_add(edge, 8, false);
    EXPECT(!wow64_amd64_region_lookup_span(edge - 1, base, &block, &stop));
    EXPECT(stop == edge);
    EXPECT(wow64_amd64_region_lookup_span(edge, edge + 5, &block, &stop));
    EXPECT(stop == edge + 5);
    EXPECT(!wow64_amd64_region_lookup_span(edge + 8, edge + 9, &block, &stop));
    EXPECT(stop == edge + 9);
    wow64_amd64_region_remove(edge, 8);
    EXPECT(region_lookup(boundary - 1, &block));
    expect_blocks(&block, 1, &halves[0], 1);
    EXPECT(wow64_amd64_region_lookup(boundary, &block));
    expect_blocks(&block, 1, &halves[1], 1);
    expect_segment(base, 4 * page, 2 * page, true, true);
    expect_snapshot(false, halves, 1);
    uint64_t saved_count = 0;
    region_info_t * saved = wow64_amd64_region_snapshot(true, &saved_count);

    wow64_amd64_region_protect(boundary - page, 2 * page, false);
    region_info_t split[] = {
        {base, page, true, true, false},
        {boundary - page, page, false, true, false},
        {boundary, page, false, true, false},
        {boundary + page, page, true, true, false},
    };
    expect_snapshot(true, split, 4);
    expect_segment(boundary - 1, 2, 1, true, false);
    wow64_amd64_region_remove(boundary - page, 2 * page);
    EXPECT(!wow64_amd64_region_lookup(boundary - 1, &block));
    EXPECT(!wow64_amd64_region_lookup(boundary, &block));
    expect_segment(boundary - page, 3 * page, page, false, false);
    expect_segment(boundary, 2 * page, page, false, false);

    /* TRACK 只填缺口。host_x 不同的相邻块仍可连续查询相同的 current_x。 */
    wow64_amd64_region_track(base, 4 * page, REGION_EXECUTE_READABLE, true);
    split[1] = (region_info_t){boundary - page, page, true, true, true};
    split[2] = (region_info_t){boundary, page, true, true, true};
    expect_snapshot(false, split, 2);
    expect_snapshot(true, split, 4);
    expect_segment(boundary, 3 * page, 2 * page, true, true);
    expect_segment(base, page - 1, page - 1, true, true);

    /* 两张表各有两种来源的旧块，首尾及块间各留一页缺口。 */
    const gaddr_t start = boundary - 5 * page;
    wow64_amd64_region_allocate(base, 4 * page, MEM_RESERVE, false);
    wow64_amd64_region_remove(boundary - page, 2 * page);
    wow64_amd64_region_track(boundary - 4 * page, page, REGION_EXECUTE_READABLE, true);
    wow64_amd64_region_track(boundary + 3 * page, page, REGION_EXECUTE_READABLE, true);
    wow64_amd64_region_allocate(start, 10 * page, MEM_COMMIT, false);
    const region_info_t existing[] = {
        {boundary - 4 * page, page, false, true, true},
        {base, page, false, false, false},
        {boundary + page, page, false, false, false},
        {boundary + 3 * page, page, false, true, true},
    };
    expect_snapshot(true, existing, 4);

    /* 一次跨界提交只改变旧块的 current_x，所有缺口按新登记处理。 */
    wow64_amd64_region_allocate(start, 10 * page, MEM_COMMIT, true);
    const region_info_t committed[] = {
        {start, page, true, true, false},
        {boundary - 4 * page, page, true, true, true},
        {boundary - 3 * page, page, true, true, false},
        {base, page, true, false, false},
        {boundary - page, page, true, true, false},
        {boundary, page, true, true, false},
        {boundary + page, page, true, false, false},
        {boundary + 2 * page, page, true, true, false},
        {boundary + 3 * page, page, true, true, true},
        {boundary + 4 * page, page, true, true, false},
    };
    expect_snapshot(false, committed, 5);
    expect_snapshot(true, committed, 10);

    /* 全段覆盖后只在各自表内合并。单独移除高表不改变低表。 */
    wow64_amd64_region_add(start, 10 * page, true);
    const region_info_t merged[] = {
        {start, 5 * page, true, true, false},
        {boundary, 5 * page, true, true, false},
    };
    expect_snapshot(true, merged, 2);
    wow64_amd64_region_protect(boundary + page, page, REGION_EXECUTE_ONLY);
    expect_segment(boundary, 3 * page, page, true, REGION_EXECUTE_READABLE);
    expect_segment(boundary + page, 2 * page, page, true, REGION_EXECUTE_ONLY);
    EXPECT(wow64_amd64_region_lookup(boundary + page, &block));
    EXPECT(block.current_x == REGION_EXECUTE_ONLY);
    EXPECT(block.allocation_x == REGION_EXECUTE_READABLE);
    wow64_amd64_region_remove(boundary, 5 * page);
    expect_snapshot(true, merged, 1);
    wow64_amd64_region_remove(start, 5 * page);
    expect_snapshot(true, NULL, 0);
    expect_blocks(saved, saved_count, halves, 2);
    common_free(saved);
    return EXIT_SUCCESS;
}
