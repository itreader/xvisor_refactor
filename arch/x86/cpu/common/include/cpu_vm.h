/**
 * @file cpu_vm.h
 * @brief x86 虚拟 CPU 硬件上下文、客户机寄存器索引与拦截表接口
 *
 * @details 定义虚拟 CPU 的硬件上下文 struct vcpu_hw_context（VMCB/VMCS
 *          指针、客户机寄存器影子值、影子页表与拦截表等）、x86 私有
 *          vCPU 数据 struct x86_vcpu_priv，并声明拦截表创建、拦截开关
 *          与 vCPU 上下文初始化、启动等接口。
 */

#ifndef __CPU_VM_H__
#define __CPU_VM_H__

#include <cpu_features.h>
#include <cpu_page_table_helper.h>
#include <libs/bitmap.h>
#include <multiboot.h>
#include <processor_flags.h>
#include <vm/vmcb.h>
#include <vm/vmx.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/** @brief MOV CRn 指令的固定字节长度；当前代码树中未见使用 */
#define MOV_CRn_INST_SZ 3

/**
 * @brief 客户机寄存器在 g_regs[] 影子数组中的索引
 *
 * @details 前 17 项为通用寄存器与 RIP，其后为控制寄存器与描述表寄存器，
 *          供 VM EXIT 时统一存取客户机寄存器。
 */
enum guest_regs {
    GUEST_REGS_RAX  = 0,
    GUEST_REGS_RCX  = 1,
    GUEST_REGS_RDX  = 2,
    GUEST_REGS_RBX  = 3,
    GUEST_REGS_RSP  = 4,
    GUEST_REGS_RBP  = 5,
    GUEST_REGS_RSI  = 6,
    GUEST_REGS_RDI  = 7,
    GUEST_REGS_R8   = 8,
    GUEST_REGS_R9   = 9,
    GUEST_REGS_R10  = 10,
    GUEST_REGS_R11  = 11,
    GUEST_REGS_R12  = 12,
    GUEST_REGS_R13  = 13,
    GUEST_REGS_R14  = 14,
    GUEST_REGS_R15  = 15,
    GUEST_REGS_RIP  = 16,
    GUEST_REGS_CR0  = 17,
    GUEST_REGS_CR1  = 18,
    GUEST_REGS_CR2  = 19,
    GUEST_REGS_CR3  = 20,
    GUEST_REGS_CR4  = 21,
    GUEST_REGS_GDTR = 22,
    GUEST_REGS_LDTR = 23,
    GUEST_REGS_TR   = 24,
    GUEST_REGS_IDTR = 25,
    NR_GUEST_REGS                        /**< 数组元素个数，兼作遍历上界 */
};

/** @name 用户态调试命令码（当前代码树中未见使用）
 * @{
 */
#define USER_CMD_ENABLE       0          /**< 使能用户态调试命令 */
#define USER_CMD_DISABLE      1          /**< 关闭用户态调试命令 */
#define USER_CMD_TEST         9          /**< 触发一次调试测试命令 */
/** @} */

/** @name 可注册的陷入拦截类型标志
 * @{
 */
#define USER_ITC_SWINT        (1 << 0)   /**< 拦截软件中断（INT n） */
#define USER_ITC_TASKSWITCH   (1 << 1)   /**< 拦截任务切换，实际表现为 CR3 写拦截 */
#define USER_ITC_SYSCALL      (1 << 2)   /**< 拦截系统调用入口 */
#define USER_ITC_IRET         (1 << 3)   /**< 拦截 IRET 指令 */
#define USER_SINGLE_STEPPING  (1 << 4)   /**< 拦截单步（RFLAGS.TF 与调试异常） */
#define USER_UNPACK           (1 << 5)   /**< 拦截解包类操作 */
#define USER_ITC_ALL          (0xFF)     /**< 上述全部拦截类型的掩码 */
/** @} */

/** @brief 用户态调试的切换模式测试值；当前代码树中未见使用 */
#define USER_TEST_SWITCHMODE  1

/** @brief 客户机中 Multiboot 信息结构的物理地址；当前代码树中未见使用 */
#define GUEST_PADDR_MBI       0x2d0e0UL

/** @name 拦截位图表大小
 * @{
 */
#define IO_INTCPT_TBL_SZ      (12 << 10) /**< I/O 端口拦截表大小：12KB，覆盖 0~0xFFFF 端口 */
#define MSR_INTCPT_TBL_SZ     (8 << 10)  /**< MSR 拦截表大小：8KB */
/** @} */

/** @brief 32 位客户机影子页表页池的阶数（2^7 页） */
#define GUEST_PGLIST_ORDER    (7)

/**
 * \define The list of pages which are used in page tables itself.
 *
 * This is a slab of pages to be used in 2 fold page tables for
 * 32-bit guest. We just use 128 pages to map at most 512 mb of
 * a 32-bit guest. If the working set of guest is more than this
 * the thrashing will happen. We will kick off some used entries
 * to make room for new ones.
 */
#define NR_32BIT_PGLIST_PAGES (0x1 << GUEST_PGLIST_ORDER)

/** @name 32 位影子页表的层级编号
 * @{
 */
enum {
    GUEST_PG_LVL_1,                      /**< 页目录一级（PDE） */
    GUEST_PG_LVL_2,                      /**< 页表一级（PTE） */

    GUEST_PG_LVL_MAX                     /**< 层级数量上界 */
};
/** @} */

/**
 * @brief 虚拟 CPU 的拦截位图表信息
 *
 * @details I/O 端口与 MSR 两张位图各自记录宿主物理地址（写入 VMCB/VMCS）
 *          与宿主虚拟地址（供宿主直接改位）。
 */
struct vcpu_intercept_table {
    physical_addr_t io_table_phys;       /**< I/O 端口拦截表的宿主物理地址 */
    physical_addr_t msr_table_phys;      /**< MSR 拦截表的宿主物理地址 */
    virtual_addr_t  io_table_virt;       /**< I/O 端口拦截表的宿主虚拟地址 */
    virtual_addr_t  msr_table_virt;      /**< MSR 拦截表的宿主虚拟地址 */
};

/**
 * @brief 虚拟 CPU 的硬件上下文
 *
 * @details 汇总一个 vCPU 运行所需的全部硬件相关状态：VMCB/VMCS 指针、
 *          客户机寄存器与控制寄存器影子值、影子页表与 32 位客户机页池、
 *          拦截表、Intel VMX 的 MSR 载入区，以及进入/退出客户机的回调。
 *          instruction_error 必须是首个字段，VMX 汇编路径会用固定偏移
 *          访问它。
 */
struct vcpu_hw_context {
    uint32_t            instruction_error; /* !!NOTE!!: This has to be first variable */
    uint32_t            sign;              /* 8-byte align */                              /**< 上下文完好性魔数，固定写入 0xdeadbeef，VMX 返回后校验 */
    struct cpuinfo_x86 *cpuinfo;                                                    /**< 宿主 CPU 特性信息 */
    struct vmcb        *vmcb;                                                       /**< AMD SVM 的 VMCB（虚拟化控制块） */
    struct vmcs        *vmcs;                                                       /**< Intel VMX 的 VMCS（虚拟机控制结构） */
    vmm_vcpu_t         *assoc_vcpu; /**< vCPU associated to this hardware context */
    uint64_t            g_regs[NR_GUEST_REGS];                                      /**< 按 enum guest_regs 索引的客户机寄存器影子值 */
    uint64_t            g_cr0;      /* till g_cr3 is what guest sees */             /**< 客户机视角的 CR0 */
    uint64_t            g_cr1;                                                              /**< 客户机视角的 CR1（保留，x86 未定义） */
    uint64_t            g_cr2;                                                              /**< 客户机视角的 CR2（缺页线性地址） */
    uint64_t            g_cr3;                                                              /**< 客户机视角的 CR3（页目录基址） */
    uint64_t            g_cr4;                                                              /**< 客户机写入的 CR4 值（影子页表启用时不直接落到宿主 CR4） */
    uint64_t            g_efer;                                                             /**< 客户机视角的 EFER MSR */
    uint64_t            g_cr8;                                                              /**< 客户机视角的 CR8（APIC 任务优先级） */
    uint64_t            g_rip;                                                              /**< 客户机视角的 RIP */
    uint64_t            vmx_last_exit_qualification;                                /**< 最近一次 VM EXIT 的 Exit Qualification */

    uint32_t           asid;                                                        /**< SVM 的客户机地址空间标识（TLB 隔离用） */
    uint64_t           eptp;                                                        /**< Intel EPT 页表指针（EPTP） */
    uint64_t           vmcs_state;                                                  /**< VMCS_STATE_LAUNCHED/ACTIVE/CURRENT 状态位组合 */
    uint64_t           n_cr3;            /* [Note] When #VMEXIT occurs with
                                          * nested paging enabled, hCR3 is not
                                          * saved back into the VMCB (vol2 p. 409)???*/
    struct page_table *shadow_pgt;       /**< Shadow page table when EPT/NPT is not available in chip */
    union page32      *shadow32_pg_list; /**< Page list for 32-bit guest and paged real mode. */
    union page32      *shadow32_pgt;     /**<32-bit page table */
    DECLARE_BITMAP(shadow32_pg_map, NR_32BIT_PGLIST_PAGES);                                 /**< 页池空闲位图，置位表示该页已占用 */
    uint32_t pgmap_free_cache;                                                              /**< 上次释放的页池索引缓存，加速下一次分配 */

    struct vcpu_intercept_table icept_table;                                          /**< I/O 与 MSR 拦截表 */

    /* Intel VMX only */
    uint32_t              msr_count;                                                  /**< 客户机 MSR 载入区中的表项个数 */
    struct vmx_msr_entry *msr_area;                                                   /**< 客户机 MSR 载入表 */

    uint32_t              host_msr_count;                                             /**< 宿主 MSR 载入区中的表项个数 */
    struct vmx_msr_entry *host_msr_area;                                              /**< 宿主 MSR 载入表 */

    int             itc_flag;       /* flags specifying which interceptions were
                               registered for this vm. */
    int             itc_skip_flag;                                                  /**< 与 itc_flag 配套的拦截标志；当前代码树中未见读写 */
    uint64_t        guest_start_pc; /* Guest will start execution from here (comes from DTS) */
    physical_addr_t vmcb_pa;                                                          /**< VMCB 的宿主物理地址 */
    physical_addr_t vmcs_pa;                                                          /**< VMCS 的宿主物理地址 */

    /* on & exit handler */
    void (*vcpu_run)(struct vcpu_hw_context *context);                                /**< 进入客户机运行的回调 */
    void (*vcpu_exit)(struct vcpu_hw_context *context);                               /**< 处理一次 VM EXIT 的回调 */
    void (*vcpu_emergency_shutdown)(struct vcpu_hw_context *context);                 /**< 紧急关闭该 vCPU 的回调 */
};

/** @name 客户机启动时使用的 GDT 选择子
 * @{
 */
#define VMM_CS32                 8  /* entry 1 of gdt ?? Xvisor also uses it. FIXME: */
#define VMM_DS32                 16 /* entry 2 of gdt ?? Xvisor also uses it. FIXME: */
#define VMM_CS64                 40 /* entry 7 of gdt */
#define VMM_DS64                 56 /* entry 5 of gdt */
/** @} */

/** @brief 客户机设备 MMIO 区域的属性组合；当前代码树中未见使用 */
#define GUEST_DEVICE_MMIO_REGION (VMM_REGION_MEMORY | VMM_REGION_VIRTUAL)

/**
 * @brief 一条 CPUID 指令的应答值
 *
 * @details 按客户机 CPUID 功能号索引保存，用于向客户机伪造宿主或定制的
 *          CPU 特性。
 */
struct cpuid_response {
    uint32_t resp_eax;                                                                /**< CPUID 返回的 EAX */
    uint32_t resp_ebx;                                                                /**< CPUID 返回的 EBX */
    uint32_t resp_ecx;                                                                /**< CPUID 返回的 ECX */
    uint32_t resp_edx;                                                                /**< CPUID 返回的 EDX */
};

/*
 * Emulated CPU information for guest.
 * Contains MSR, related vm control block, etc.
 */
/**
 * @brief x86 vCPU 的架构私有数据
 *
 * @details 保存对客户机暴露的 CPUID 应答表（标准功能号与扩展功能号）、
 *          能力掩码、关联的硬件上下文以及待注入客户机的中断标记，
 *          所有改写均需持有 lock。
 */
struct x86_vcpu_priv {
    vmm_spinlock_t          lock;                                                     /**< 保护本结构的自旋锁 */
    uint64_t                capabilities;                                             /**< 对客户机暴露的能力位；当前代码树中未见读写 */
    struct cpuid_response   extended_funcs[CPUID_EXTENDED_FUNC_LIMIT - CPUID_EXTENDED_LFUNCEXTD]; /**< 扩展功能号 CPUID 应答表 */
    struct cpuid_response   standard_funcs[CPUID_BASE_FUNC_LIMIT];                     /**< 标准功能号 CPUID 应答表 */
    uint32_t                max_base_cpuid;                                           /**< 支持的最大标准 CPUID 功能号 */
    uint32_t                max_extended_cpuid;                                       /**< 支持的最大扩展 CPUID 功能号 */
    struct vcpu_hw_context *hw_context;                                               /**< 该 vCPU 对应的硬件上下文 */
    int                     int_pending; /* vector to be taken in guest */
};

/** @name vCPU 与硬件上下文互访宏
 * @{
 */
#define x86_vcpu_private(vcpu)                ((struct x86_vcpu_priv *)((vcpu)->arch_private))              /**< 取 vCPU 的 x86 私有数据 */
#define x86_vcpu_guest(vcpu)                  ((struct vmm_guest *)((vcpu)->guest))                          /**< 取 vCPU 所属客户机 */
#define x86_vcpu_hw_context_guest(hw_context) (x86_vcpu_guest(hw_context->assoc_vcpu))                       /**< 取硬件上下文所属客户机 */

#define x86_vcpu_hw_context(vcpu)             ((struct vcpu_hw_context *)(((struct x86_vcpu_priv *)((vcpu)->arch_private))->hw_context)) /**< 取 vCPU 的硬件上下文 */
/** @} */

/**
 * @brief 打印客户机缺页异常的错误码
 *
 * 用于把 x86 Page Fault error-code 的各位含义输出到控制台，便于调试
 * 影子页表与嵌套页表缺页路径。
 *
 * @param errcode Page Fault 错误码（P/W/U 等标志位的组合）
 * @note 当前代码树中只有声明，未找到对应实现
 */
extern void print_page_errorcode(uint64_t errcode);

/**
 * @brief 为虚拟 CPU 分配一张拦截位图表（I/O 端口或 MSR）
 *
 * 按 size 向上取整到页分配宿主页面，将其清零后返回对应的物理地址，
 * 供 VMCB/VMCS 中的拦截表基址字段使用。
 *
 * @param size 拦截表所需的字节大小
 * @param table_vaddr 输出参数，写入拦截表的宿主虚拟地址；虚实地址转换
 *                    失败时不写入
 * @return 成功返回拦截表的宿主物理地址；地址转换失败返回 0（此时页面已泄漏）
 */
extern physical_addr_t cpu_create_vcpu_intercept_table(size_t size, virtual_addr_t *table_vaddr);
/**
 * @brief 释放虚拟 CPU 的拦截位图表
 *
 * @param vaddr 拦截表的宿主虚拟地址（创建时返回的输出参数）
 * @param size 创建时使用的表字节大小，用于换算页数
 * @return 返回 vmm_host_free_pages() 的结果：成功为 VMM_OK，失败为错误码
 */
extern int             cpu_free_vcpu_intercept_table(virtual_addr_t vaddr, size_t size);
/**
 * @brief 关闭虚拟 CPU 上指定的陷入拦截
 *
 * 按 flags 中置位的 USER_ITC_* 位清除 VMCB 对应的拦截位：任务切换清 CR3
 * 写拦截，软件中断与 syscall 清 INTRCPT_INTN，iret 清 INTRCPT_IRET，单步
 * 清 rflags 的 TF 位与调试异常拦截。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vmcb
 * @param flags USER_ITC_* 标志位的组合；未置位的项不做任何修改
 * @note 只操作 VMCB（AMD SVM 路径），且未屏蔽拦截位以外的 USER_ITC_* 位
 */
extern void            cpu_disable_vcpu_intercept(struct vcpu_hw_context *context, int flags);
/**
 * @brief 开启虚拟 CPU 上指定的陷入拦截
 *
 * 按 flags 中置位的 USER_ITC_* 位设置 VMCB 对应的拦截位：任务切换设置
 * CR3 写拦截，软件中断设置 INTRCPT_INTN，iret 设置 INTRCPT_IRET。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vmcb
 * @param flags USER_ITC_* 标志位的组合；syscall 与单步等其它位当前被忽略
 */
extern void            cpu_enable_vcpu_intercept(struct vcpu_hw_context *context, int flags);
/**
 * @brief 开启客户机对某个 I/O 端口的访问拦截
 *
 * 在 I/O 拦截位图中把该端口对应的比特置 1：以 ioport >> 3 定位字节，
 * 以 ioport & 0x7 定位字节内的位。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 io_table_virt
 * @param ioport 需要拦截的 I/O 端口号
 */
extern void            enable_ioport_intercept(struct vcpu_hw_context *context, uint32_t ioport);
/**
 * @brief 关闭客户机对某个 I/O 端口的访问拦截
 *
 * 清除 enable_ioport_intercept() 所设置的同一比特，使该端口的访问不再
 * 触发陷入。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 io_table_virt
 * @param ioport 需要放开拦截的 I/O 端口号
 */
extern void            disable_ioport_intercept(struct vcpu_hw_context *context, uint32_t ioport);
/**
 * @brief 初始化虚拟 CPU 的硬件上下文
 *
 * 依次分配影子页表、32 位客户机影子页表页池（并取出首个页表页）、I/O 与
 * MSR 拦截表，随后按 CPU 厂商调用 amd_setup_vm_control() 或
 * intel_setup_vm_control() 建立 VM 控制块。任一步失败都会跳转到错误路径
 * 释放已分配的资源。
 *
 * @param cpuinfo 宿主 CPU 信息，提供厂商等特性，记入 context->cpuinfo
 * @param context 待初始化的虚拟 CPU 硬件上下文
 * @return 全部资源就绪且 VM 控制块建立成功返回 VMM_OK；分配失败、厂商未知
 *         或 VM 控制块建立失败返回 VMM_ERR_FAIL
 */
extern int             cpu_init_vcpu_hw_context(struct cpuinfo_x86 *cpuinfo, struct vcpu_hw_context *context);
/**
 * @brief 启动虚拟 CPU 进入客户机运行循环
 *
 * 无限循环调用 context->vcpu_run()，每次返回表示一次 #VMEXIT 已被处理，
 * 随即再次进入客户机。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vcpu_run 回调
 * @note 正常情况下不会返回
 */
extern void            cpu_boot_vcpu(struct vcpu_hw_context *context);

/**
 * @brief 识别 CPU 厂商并开启其虚拟扩展（SVM/VMX）
 *
 * AMD 走 amd_init()，Intel 走 intel_init()。
 *
 * @param cpuinfo 宿主 CPU 信息，用于判断厂商
 * @return 返回 amd_init()/intel_init() 的执行结果；厂商未知时不会返回，
 *         直接 vmm_panic()
 */
extern int cpu_enable_vm_extensions(struct cpuinfo_x86 *cpuinfo);

#endif /* __CPU_VM_H__ */
