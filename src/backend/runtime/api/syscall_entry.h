enum {
    SYSCALL_ENTRY_SIZE = 64,
    SYSCALL_ENTRY_TAIL = 32,
};

#if defined(_WIN64)
/** @brief 在 AMD64 原生入口槽内编码原指令及返回后所需的 RCX 恢复。
 * @param pc 实际系统调用指令的地址。
 * @param next_pc 该指令在原地址的下一条指令地址。
 * @param entry 可写的槽内代码区，槽尾由调用方准备。
 */
#if defined(WINUC_WOW64_NATIVE)
void wow64_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t *entry)
#else
static void syscall_entry_write_amd64(gaddr_t pc, gaddr_t next_pc, uint8_t *entry)
#endif
{
    size_t size = (size_t)(next_pc - pc);
    memcpy(entry, (const void *)(uintptr_t)pc, size);
    uint8_t * resume = entry + size;
    resume[0] = 0x48;
    resume[1] = 0xb9; /* mov rcx, imm64 */
    memcpy(resume + 2, &next_pc, sizeof(next_pc));
    resume[10] = 0xeb; /* jmp to the fixed tail of this slot */
    resume[11] = (uint8_t)(SYSCALL_ENTRY_TAIL - size - 12);
}
#endif

#if !defined(WINUC_WOW64_NATIVE)
typedef struct syscall_entry_slot {
    uint8_t code[SYSCALL_ENTRY_TAIL];
    uint8_t tail[SYSCALL_ENTRY_SIZE - SYSCALL_ENTRY_TAIL - 1];
    uint8_t occupied;
} syscall_entry_slot_t;

typedef struct syscall_entry_page {
    struct syscall_entry_page * next;
    syscall_entry_slot_t * slots;
    size_t slot_count;
    size_t cursor;
} syscall_entry_page_t;

/* The carrier owns the process pool. Published pages live until exit. */
static syscall_entry_page_t * syscall_entry_pages;

/** @brief 回收未成功发布到进程级入口池的页。
 * @param page 定义页内槽及其虚拟内存分配的记录，由此调用消费。
 */
static void syscall_entry_page_release(syscall_entry_page_t * page)
{
    if (!VirtualFree(page->slots, 0, MEM_RELEASE))
        trace_failure_fatal("runtime_failure operation=VirtualFree(syscall entry) error=%u",
            (unsigned)GetLastError());
    common_free(page);
}

/** @brief 取得可执行入口页并准备每个槽的固定尾代码。
 * @param page_count 分配的实际页面数。
 * @return 带有已占用首槽的尚未发布页，由调用方发布或回收。
 */
static syscall_entry_page_t * syscall_entry_page_create(size_t page_count)
{
    size_t size = page_count * common_page_size;
    syscall_entry_slot_t * slots = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!slots)
        trace_failure_fatal("runtime_failure operation=VirtualAlloc(syscall entry) error=%u",
            (unsigned)GetLastError());

    /* mov byte ptr [rip+disp32], 0; jmp rcx. Both preserve flags. */
    static const uint8_t tail[] = {
        0xc6, 0x05, offsetof(syscall_entry_slot_t, occupied) - SYSCALL_ENTRY_TAIL - 7, 0, 0, 0, 0,
        0xff, 0xe1,
    };
    size_t slot_count = size / sizeof(*slots);
    for (size_t slot = 0; slot < slot_count; ++slot)
        memcpy(slots[slot].tail, tail, sizeof(tail));
    if (!FlushInstructionCache(GetCurrentProcess(), slots, size))
        trace_failure_fatal("runtime_failure operation=FlushInstructionCache(syscall tails) error=%u",
            (unsigned)GetLastError());

    syscall_entry_page_t * page = common_alloc(sizeof(*page));
    *page = (syscall_entry_page_t){
        .slots = slots,
        .slot_count = slot_count,
        .cursor = 1,
    };
    slots[0].occupied = 1;
    return page;
}

/** @brief 从可用池中领取原生入口槽，必要时发布新页。
 * @return 已占用的槽，供本次调用写入可执行入口。
 */
static syscall_entry_slot_t * syscall_entry_reserve(void)
{
    while (true) {
        syscall_entry_page_t * head = __atomic_load_n(&syscall_entry_pages, __ATOMIC_ACQUIRE);
        for (syscall_entry_page_t * page = head; page; page = page->next) {
            size_t count = page->slot_count;
            size_t index = __atomic_fetch_add(&page->cursor, 1, __ATOMIC_RELAXED) % count;
            for (size_t remaining = count; remaining; --remaining) {
                syscall_entry_slot_t * slot = &page->slots[index];
                uint8_t vacant = 0;
                if (!__atomic_load_n(&slot->occupied, __ATOMIC_RELAXED) &&
                    __atomic_compare_exchange_n(&slot->occupied, &vacant, 1, false,
                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return slot;
                if (++index == count) index = 0;
            }
        }

        syscall_entry_page_t * page = syscall_entry_page_create(head ? 1 : 2);
        page->next = head;
        if (__atomic_compare_exchange_n(&syscall_entry_pages, &head, page, false,
            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return page->slots;
        syscall_entry_page_release(page);
    }
}

/** @brief 生成同实际指令 ABI 的原生执行入口并刷新指令缓存。
 * @param pc 原系统调用指令地址。
 * @param next_pc 原指令下一条的地址。
 * @param amd64 原指令是否处于 AMD64 模式，供 PE32 承载选择写入路径。
 * @return 本次生成的可执行代码地址。
 */
static gaddr_t syscall_entry_emit(gaddr_t pc, gaddr_t next_pc, bool amd64)
{
    syscall_entry_slot_t * slot = syscall_entry_reserve();
    uint8_t * code = slot->code;
#if defined(_WIN64)
    syscall_entry_write_amd64(pc, next_pc, code);
#else
    if (amd64) {
        wow64_call_amd64_api_syscall_write(pc, next_pc, code);
    } else {
        size_t size = (size_t)(next_pc - pc);
        memcpy(code, (const void *)(uintptr_t)pc, size);
        code[size] = 0xe9;
        uint32_t displacement = (uint32_t)next_pc - (uint32_t)(uintptr_t)(code + size + 5);
        memcpy(code + size + 1, &displacement, sizeof(displacement));
    }
#endif
    if (!FlushInstructionCache(GetCurrentProcess(), code, sizeof(slot->code)))
        trace_failure_fatal("runtime_failure operation=FlushInstructionCache(syscall entry) error=%u",
            (unsigned)GetLastError());
    return (gaddr_t)(uintptr_t)code;
}
#endif
