/**
 * Copyright (c) 2018 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file cpu_vcpu_helper.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU 辅助函数的实现
 *
 * @details 实现客户机/VCPU 的创建与销毁、VCPU 上下文切换时的 CSR 与
 *          浮点/RVV 状态保存恢复，以及通用寄存器、私有寄存器、异常
 *          寄存器与陷入统计信息的转储。
 */

#include <arch_barrier.h>
#include <arch_guest.h>
#include <arch_vcpu.h>
#include <generic_mmu.h>
#include <vio/vmm_vserial.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_page_pool.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#include <cpu_guest_serial.h>
#include <cpu_hwcap.h>
#include <cpu_sbi.h>
#include <cpu_tlb.h>
#include <cpu_vcpu_fp.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_rvv.h>
#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_timer.h>
#include <cpu_vcpu_trap.h>
#include <riscv_csr.h>
#include <riscv_lrsc.h>
#include <riscv_timex.h>

#ifdef RVV_ENABLED
/** @brief V 扩展（向量扩展）在 ISA 位图中的掩码 */
#define RISCV_ISA_EXTENSION_MASK_V riscv_isa_extension_mask(v)
#else
/** @brief 未启用 RVV 时 V 扩展的掩码固定为 0 */
#define RISCV_ISA_EXTENSION_MASK_V 0ul
#endif

/** @brief 客户机 VCPU 允许使用的 ISA 扩展集合 */
#define RISCV_ISA_ALLOWED                                                                                                                            \
    (riscv_isa_extension_mask(a) | riscv_isa_extension_mask(c) | riscv_isa_extension_mask(d) | riscv_isa_extension_mask(f) |                         \
     riscv_isa_extension_mask(i) | riscv_isa_extension_mask(m) | riscv_isa_extension_mask(h) | RISCV_ISA_EXTENSION_MASK_V |                          \
     riscv_isa_extension_mask(SSTC))

/**
 * @brief 虚拟串口事件通知回调
 *
 * @param nb 通知块，即 riscv_guest_serial 中的 vser_client 成员
 * @param evt 事件类型（虚拟串口创建或销毁）
 * @param data 事件数据，指向 struct vmm_vserial_event
 * @return 处理成功返回 NOTIFY_OK，与客户机无关的事件返回 NOTIFY_DONE
 *
 * @details 客户机首次创建同名虚拟串口时记录该串口，串口销毁时清除记录。
 */
static int guest_vserial_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    int                        ret = NOTIFY_OK;
    struct vmm_vserial_event  *e   = data;
    struct riscv_guest_serial *gs  = container_of(nb, struct riscv_guest_serial, vser_client);

    if (evt == VMM_VSERIAL_EVENT_CREATE) {
        if ((gs->vserial == NULL) && (strncmp(e->vser->name, gs->guest->name, strlen(gs->guest->name)) == 0)) {
            gs->vserial = e->vser;
        }
    } else if (evt == VMM_VSERIAL_EVENT_DESTROY) {
        if (e->vser == gs->vserial) {
            gs->vserial = NULL;
        }
    } else {
        ret = NOTIFY_DONE;
    }

    return ret;
}

/**
 * @brief 初始化客户机的架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 *
 * @details 仅在首次复位（reset_count 为 0）时执行：检查 H 扩展与 SBI
 *          远程刷新能力，分配 G 阶段页表与客户机串口状态，并注册虚拟
 *          串口通知客户端。
 */
int arch_guest_init(struct vmm_guest *guest)
{
    struct riscv_guest_priv *private;
    struct riscv_guest_serial *gserial;
    uint32_t                   page_table_attr, page_table_hw_tag;
    int                        rc;

    if (guest->reset_count == 0U) {
        if (!riscv_isa_extension_available(NULL, h) || (sbi_has_0_2_rfence() == 0)) {
            return VMM_ERR_INVALID;
        }

        guest->arch_private = vmm_malloc(sizeof(struct riscv_guest_priv));

        if (guest->arch_private == NULL) {
            return VMM_ERR_NOMEM;
        }

        private             = riscv_guest_private(guest);

        private->time_delta = -get_cycles64();

        page_table_hw_tag   = 0;
        page_table_attr     = MMU_ATTR_REMOTE_TLB_FLUSH;

        if (riscv_stage2_vmid_available()) {
            page_table_hw_tag = guest->id;
            page_table_attr |= MMU_ATTR_HW_TAG_VALID;
        }

        private->page_table = mmu_page_table_alloc(MMU_STAGE2, -1, page_table_attr, page_table_hw_tag);

        if (private->page_table == NULL) {
            vmm_free(guest->arch_private);
            guest->arch_private = NULL;
            return VMM_ERR_NOMEM;
        }

        private->guest_serial = vmm_malloc(sizeof(struct riscv_guest_serial));

        if (private->guest_serial == NULL) {
            mmu_page_table_free(riscv_guest_private(guest)->page_table);
            vmm_free(guest->arch_private);
            guest->arch_private = NULL;
            return VMM_ERR_NOMEM;
        }

        gserial                            = riscv_guest_serial(guest);
        gserial->guest                     = guest;

        gserial->vser_client.notifier_call = &guest_vserial_notification;
        gserial->vser_client.priority      = 0;
        rc                                 = vmm_vserial_register_client(&gserial->vser_client);

        if (rc != 0) {
            vmm_free(gserial);
            mmu_page_table_free(riscv_guest_private(guest)->page_table);
            vmm_free(guest->arch_private);
            guest->arch_private = NULL;
            return rc;
        }
    }

    return VMM_OK;
}

/**
 * @brief 释放客户机的架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK，页表释放失败时返回对应错误码
 */
int arch_guest_deinit(struct vmm_guest *guest)
{
    int                        rc;
    struct riscv_guest_serial *gs;

    if (guest->arch_private != NULL) {
        gs = riscv_guest_serial(guest);

        rc = mmu_page_table_free(riscv_guest_private(guest)->page_table);

        if (rc != 0) {
            return rc;
        }

        if (gs != NULL) {
            vmm_vserial_unregister_client(&gs->vser_client);
            vmm_free(gs);
        }

        vmm_free(guest->arch_private);
    }

    return VMM_OK;
}

/**
 * @brief 客户机添加内存区域时的架构回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 新增的内存区域（当前未使用）
 * @return 固定返回 VMM_OK
 */
int arch_guest_add_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 客户机删除内存区域时的架构回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 被删除的内存区域（当前未使用）
 * @return 固定返回 VMM_OK
 */
int arch_guest_del_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 初始化虚拟 CPU
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 *
 * @details 为普通 VCPU 与孤儿 VCPU 设置初始栈、sepc 与 sstatus；普通 VCPU
 *          首次初始化时还会解析设备树中的 ISA 字符串、分配 ISA 位图，并
 *          初始化嵌套虚拟化、定时器、RVV 与 SBI 状态。
 */
int arch_vcpu_init(vmm_vcpu_t *vcpu)
{
    int            rc = VMM_OK;
    const char    *attr;
    virtual_addr_t sp, sp_exec;

    /* 确定栈的位置 */
    if (vcpu->is_normal) {
        sp      = 0;
        sp_exec = vcpu->stack_virtual_address + vcpu->stack_size;
        sp_exec = sp_exec & ~(__SIZEOF_POINTER__ - 1);
    } else {
        sp = vcpu->stack_virtual_address + vcpu->stack_size;
        sp = sp & ~(__SIZEOF_POINTER__ - 1);

        if (vcpu->reset_count == 0U) {
            /* 首次分配异常栈 */
            sp_exec = vmm_page_pool_alloc(VMM_PAGE_POOL_NORMAL, VMM_SIZE_TO_PAGE(CONFIG_IRQ_STACK_SIZE));

            if (sp_exec == 0U) {
                return VMM_ERR_NOMEM;
            }

            sp_exec += CONFIG_IRQ_STACK_SIZE;
        } else {
            sp_exec = riscv_regs(vcpu)->sp_exec;
        }
    }

    /* 孤儿 VCPU 与普通 VCPU 共同的处理 */
    memset(riscv_regs(vcpu), 0, sizeof(arch_regs_t));
    riscv_regs(vcpu)->sepc    = vcpu->start_pc;
    riscv_regs(vcpu)->sstatus = SSTATUS_SPP | SSTATUS_SPIE;
    riscv_regs(vcpu)->sp      = sp;
    riscv_regs(vcpu)->sp_exec = sp_exec;
    riscv_regs(vcpu)->hstatus = 0;

    /* 孤儿 VCPU 到此处理完毕 */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* 以下初始化仅针对普通 VCPU */

    /* 首次初始化私有上下文 */
    if (vcpu->reset_count == 0U) {
        /* 检查设备树中的 compatible 字符串是否受支持 */
        rc = vmm_device_tree_read_string(vcpu->node, VMM_DEVICE_TREE_COMPATIBLE_ATTR_NAME, &attr);

        if (rc != 0) {
            goto fail;
        }

        if (strcmp(attr, "riscv,generic") != 0) {
            rc = VMM_ERR_INVALID;
            goto fail;
        }

        /* 分配私有上下文 */
        vcpu->arch_private = vmm_zalloc(sizeof(struct riscv_priv));

        if (vcpu->arch_private == NULL) {
            rc = VMM_ERR_NOMEM;
            goto fail;
        }

        /* 设置寄存器位宽 */
        riscv_private(vcpu)->xlen = riscv_xlen;

        /* 分配 ISA 特性位图 */
        riscv_private(vcpu)->isa  = vmm_zalloc(bitmap_estimate_size(RISCV_ISA_EXT_MAX));

        if (riscv_private(vcpu)->isa == NULL) {
            rc = VMM_ERR_NOMEM;
            goto fail_free_priv;
        }

        /* 解析 VCPU 的 ISA 字符串 */
        attr = NULL;
        rc   = vmm_device_tree_read_string(vcpu->node, "riscv,isa", &attr);

        if ((rc != 0) || (attr == NULL)) {
            rc = VMM_ERR_INVALID;
            goto fail_free_isa;
        }

        rc = riscv_isa_parse_string(attr, &riscv_private(vcpu)->xlen, riscv_private(vcpu)->isa, RISCV_ISA_EXT_MAX);

        if (rc != 0) {
            goto fail_free_isa;
        }

        if (riscv_private(vcpu)->xlen > riscv_xlen) {
            rc = VMM_ERR_INVALID;
            goto fail_free_isa;
        }

        riscv_private(vcpu)->isa[0] &= RISCV_ISA_ALLOWED;

        /* VCPU 的 ISA 位图需要与主机 ISA 位图按位与 */
        bitmap_and(riscv_private(vcpu)->isa, riscv_private(vcpu)->isa, riscv_isa_extension_host(), RISCV_ISA_EXT_MAX);

        /* 仅当 AIA CSR 可用时才提供 H 扩展 */
        if (!riscv_isa_extension_available(NULL, SxAIA)) {
            riscv_private(vcpu)->isa[0] &= ~riscv_isa_extension_mask(h);
        }

        /* 初始化嵌套虚拟化状态 */
        rc = cpu_vcpu_nested_init(vcpu);

        if (rc != 0) {
            goto fail_free_isa;
        }

        /* 初始化定时器状态 */
        rc = cpu_vcpu_timer_init(vcpu);

        if (rc != 0) {
            goto fail_free_nested;
        }

        /* 初始化 RVV 状态 */
        rc = cpu_vcpu_rvv_init(vcpu);

        if (rc != 0) {
            goto fail_free_nested;
        }

        /*
         * 初始化 SBI 状态
         * 注意：这必须是最后一步初始化。
         */
        rc = cpu_vcpu_sbi_init(vcpu);

        if (rc != 0) {
            goto fail_free_timer;
        }
    }

    /* 将 a0 设置为 VCPU 子 ID（即虚拟 HARTID） */
    riscv_regs(vcpu)->a0 = vcpu->subid;

    /* 更新 HSTATUS */
    riscv_regs(vcpu)->hstatus |= HSTATUS_VTW;
    riscv_regs(vcpu)->hstatus |= HSTATUS_SPVP;
    riscv_regs(vcpu)->hstatus |= HSTATUS_SPV;

    /* TODO: 在 64 位主机上为 32 位客户机更新 HSTATUS.VSXL */

    /* TODO: 为大端客户机更新 HSTATUS.VSBE */

    /* 复位统计信息 */
    memset(riscv_stats_private(vcpu), 0, sizeof(struct riscv_priv_stats));

    /* 更新 VCPU 的 CSR 状态 */
    riscv_private(vcpu)->hie        = 0;
    riscv_private(vcpu)->hip        = 0;
    riscv_private(vcpu)->hvip       = 0;
    riscv_private(vcpu)->henvcfg    = 0;
    riscv_private(vcpu)->vsstatus   = 0;
    riscv_private(vcpu)->vstvec     = 0;
    riscv_private(vcpu)->vsscratch  = 0;
    riscv_private(vcpu)->vsepc      = 0;
    riscv_private(vcpu)->vscause    = 0;
    riscv_private(vcpu)->vstval     = 0;
    riscv_private(vcpu)->vsatp      = 0;

    /* 默认允许 VU 模式访问 CY、TM 与 IR 计数器 */
    riscv_private(vcpu)->scounteren = 7;

    /* 初始化 stateen 配置 */
    riscv_private(vcpu)->hstateen0  = SMSTATEEN0_HSENVCFG;

    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SMSTATEEN)) {
        riscv_private(vcpu)->hstateen0 |= SMSTATEEN0_SSTATEEN0;
    }

    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSAIA)) {
        riscv_private(vcpu)->hstateen0 |= SMSTATEEN0_CSRIND;
        riscv_private(vcpu)->hstateen0 |= SMSTATEEN0_AIA;
        riscv_private(vcpu)->hstateen0 |= SMSTATEEN0_AIA_IMSIC;
    }

    /* 复位嵌套虚拟化状态 */
    cpu_vcpu_nested_reset(vcpu);

    /* 复位浮点状态 */
    cpu_vcpu_fp_reset(vcpu);
    cpu_vcpu_rvv_reset(vcpu);

    /* 复位定时器 */
    cpu_vcpu_timer_reset(vcpu);

    return VMM_OK;

fail_free_timer:
    cpu_vcpu_timer_deinit(vcpu);
fail_free_nested:
    cpu_vcpu_nested_deinit(vcpu);
fail_free_isa:
    vmm_free(riscv_private(vcpu)->isa);
    riscv_private(vcpu)->isa = NULL;
fail_free_priv:
    vmm_free(vcpu->arch_private);
    vcpu->arch_private = NULL;
fail:
    return rc;
}

/**
 * @brief 销毁虚拟 CPU 并释放其架构资源
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK
 */
int arch_vcpu_deinit(vmm_vcpu_t *vcpu)
{
    virtual_addr_t sp_exec;

    /* 为孤儿 VCPU 释放异常栈 */
    if (!vcpu->is_normal) {
        sp_exec = riscv_regs(vcpu)->sp_exec - CONFIG_IRQ_STACK_SIZE;
        vmm_page_pool_free(VMM_PAGE_POOL_NORMAL, sp_exec, VMM_SIZE_TO_PAGE(CONFIG_IRQ_STACK_SIZE));
    }

    /* 孤儿 VCPU 与普通 VCPU 共同的处理 */

    /* 清空架构寄存器 */
    memset(riscv_regs(vcpu), 0, sizeof(arch_regs_t));

    /* 孤儿 VCPU 无需其他处理 */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* 清理 SBI 状态 */
    cpu_vcpu_sbi_deinit(vcpu);

    /* 清理 RVV 状态 */
    cpu_vcpu_rvv_deinit(vcpu);

    /* 清理定时器 */
    cpu_vcpu_timer_deinit(vcpu);

    /* 清理嵌套虚拟化状态 */
    cpu_vcpu_nested_deinit(vcpu);

    /* 释放 ISA 位图 */
    vmm_free(riscv_private(vcpu)->isa);
    riscv_private(vcpu)->isa = NULL;

    /* 释放私有上下文 */
    vmm_free(vcpu->arch_private);
    vcpu->arch_private = NULL;

    return VMM_OK;
}

/**
 * @brief 切换虚拟 CPU 的架构上下文
 *
 * @param vcpu_on_thread 即将被换下的虚拟 CPU，为 NULL 表示无需保存现场
 * @param vcpu 即将运行的虚拟 CPU
 * @param regs 指向当前 HART 的架构寄存器集合
 *
 * @details 先保存旧 VCPU 的通用寄存器、客户机 CSR、浮点/RVV 与定时器状态，
 *          再恢复新 VCPU 的相应状态，并根据是否处于嵌套虚拟化模式更新
 *          stateen、envcfg、G 阶段页表与中断委托配置。
 */
void arch_vcpu_switch(vmm_vcpu_t *vcpu_on_thread, vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    struct riscv_priv *private;

    if (vcpu_on_thread != NULL) {
        memcpy(riscv_regs(vcpu_on_thread), regs, sizeof(*regs));

        if (vcpu_on_thread->is_normal) {
            private             = riscv_private(vcpu_on_thread);
            private->hie        = csr_read(CSR_HIE);
            private->hip        = csr_read(CSR_HIP);
            private->hvip       = csr_read(CSR_HVIP);
            private->vsstatus   = csr_read(CSR_VSSTATUS);
            private->vstvec     = csr_read(CSR_VSTVEC);
            private->vsscratch  = csr_read(CSR_VSSCRATCH);
            private->vsepc      = csr_read(CSR_VSEPC);
            private->vscause    = csr_read(CSR_VSCAUSE);
            private->vstval     = csr_read(CSR_VSTVAL);
            private->vsatp      = csr_read(CSR_VSATP);
            private->scounteren = csr_read(CSR_SCOUNTEREN);

            if (riscv_isa_extension_available(private->isa, SMSTATEEN)) {
                private->sstateen0 = csr_read(CSR_SSTATEEN0);
            }

            cpu_vcpu_fp_save(vcpu_on_thread, regs);
            cpu_vcpu_rvv_save(vcpu_on_thread, regs);
            cpu_vcpu_timer_save(vcpu_on_thread);
        }

        clrx();
    }

    memcpy(regs, riscv_regs(vcpu), sizeof(*regs));

    if (vcpu->is_normal) {
        private = riscv_private(vcpu);
        csr_write(CSR_HIE, private->hie);
        csr_write(CSR_HVIP, private->hvip);
        csr_write(CSR_VSSTATUS, private->vsstatus);
        csr_write(CSR_VSTVEC, private->vstvec);
        csr_write(CSR_VSSCRATCH, private->vsscratch);
        csr_write(CSR_VSEPC, private->vsepc);
        csr_write(CSR_VSCAUSE, private->vscause);
        csr_write(CSR_VSTVAL, private->vstval);
        csr_write(CSR_VSATP, private->vsatp);
        csr_write(CSR_SCOUNTEREN, private->scounteren);

        if (riscv_isa_extension_available(private->isa, SMSTATEEN)) {
            csr_write(CSR_SSTATEEN0, private->sstateen0);
        }

        cpu_vcpu_stateen_update(vcpu, riscv_nested_virt(vcpu));
        cpu_vcpu_envcfg_update(vcpu, riscv_nested_virt(vcpu));
        cpu_vcpu_timer_restore(vcpu);
        cpu_vcpu_fp_restore(vcpu, regs);
        cpu_vcpu_rvv_restore(vcpu, regs);
        cpu_vcpu_gstage_update(vcpu, riscv_nested_virt(vcpu));
        cpu_vcpu_irq_deleg_update(vcpu, riscv_nested_virt(vcpu));
    } else {
        cpu_vcpu_irq_deleg_update(vcpu, FALSE);
    }
}

/**
 * @brief VCPU 上下文切换后的收尾处理
 *
 * @param vcpu 已切换到的虚拟 CPU（当前未使用）
 * @param regs 当前的架构寄存器集合（当前未使用）
 */
void arch_vcpu_post_switch(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* 目前无需做任何处理。 */
}

/**
 * @brief 更新 stateen 配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 *
 * @details 非嵌套时写入 VCPU 保存的 hstateen0，嵌套时清零以让虚拟 HS 模式
 *          自行管理；不支持 SMSTATEEN 扩展时直接返回。
 */
void cpu_vcpu_stateen_update(vmm_vcpu_t *vcpu, bool nested_virt)
{
    uint64_t hstateen0;

    if (!riscv_isa_extension_available(NULL, SMSTATEEN)) {
        return;
    }

    hstateen0 = (nested_virt) ? 0 : riscv_private(vcpu)->hstateen0;
#ifdef CONFIG_32BIT
    csr_write(CSR_HSTATEEN0, (uint32_t)hstateen0);
    csr_write(CSR_HSTATEEN0H, (uint32_t)(hstateen0 >> 32));
#else
    csr_write(CSR_HSTATEEN0, hstateen0);
#endif
}

/**
 * @brief 更新环境配置（envcfg）
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 *
 * @details 非嵌套时写入 VCPU 保存的 henvcfg，嵌套时清零。
 */
void cpu_vcpu_envcfg_update(vmm_vcpu_t *vcpu, bool nested_virt)
{
    uint64_t henvcfg = (nested_virt) ? 0 : riscv_private(vcpu)->henvcfg;

#ifdef CONFIG_32BIT
    csr_write(CSR_HENVCFG, (uint32_t)henvcfg);
    csr_write(CSR_HENVCFGH, (uint32_t)(henvcfg >> 32));
#else
    csr_write(CSR_HENVCFG, henvcfg);
#endif
}

/**
 * @brief 更新中断委托配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 *
 * @details 嵌套虚拟化时关闭中断委托并开启 sip/siph、sie/sieh 陷入，
 *          以便虚拟 HS 模式接管中断；否则恢复默认中断委托。
 */
void cpu_vcpu_irq_deleg_update(vmm_vcpu_t *vcpu, bool nested_virt)
{
    if (vcpu->is_normal && nested_virt) {
        /* 关闭中断委托 */
        csr_write(CSR_HIDELEG, 0);

        /* 开启 sip/siph 与 sie/sieh 的陷入 */
        if (riscv_isa_extension_available(NULL, SxAIA)) {
            csr_set(CSR_HVICTL, HVICTL_VTI);
        }
    } else {
        /* 开启中断委托 */
        csr_write(CSR_HIDELEG, HIDELEG_DEFAULT);

        /* 关闭 sip/siph 与 sie/sieh 的陷入 */
        if (riscv_isa_extension_available(NULL, SxAIA)) {
            csr_clear(CSR_HVICTL, HVICTL_VTI);
        }
    }
}

/**
 * @brief 更新 G 阶段页表配置
 *
 * @param vcpu 目标虚拟 CPU
 * @param nested_virt 是否处于嵌套虚拟化模式
 *
 * @details 嵌套虚拟化时切换到 VS 阶段的页表，否则使用客户机的 G 阶段页表；
 *          若页表没有硬件标签，则同时刷新 G 阶段与 VS 阶段的 TLB。
 */
void cpu_vcpu_gstage_update(vmm_vcpu_t *vcpu, bool nested_virt)
{
    struct mmu_page_table *page_table = (nested_virt) ? riscv_nested_private(vcpu)->page_table : riscv_guest_private(vcpu->guest)->page_table;

    mmu_stage2_change_page_table(page_table);

    if (!mmu_page_table_has_hw_tag(page_table)) {
        /*
         * 在没有 VMID 的情况下，需要同时从 G 阶段 TLB 和 VS 阶段 TLB
         * 中失效与所有客户机相关的表项。
         *
         * 注意：由于缺少 VMID，VS 阶段 TLB 中同样没有 VMID 标记，因此
         * 为避免一个客户机看到其他客户机的 VS 阶段映射，必须同时失效
         * VS 阶段 TLB 表项。
         */
        __hfence_gvma_all();
        __hfence_vvma_all();
    }
}

/**
 * @brief 输出通用寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param regs 要输出的架构寄存器集合
 */
void cpu_vcpu_dump_general_regs(vmm_char_device_t *cdev, arch_regs_t *regs)
{
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "       zero", regs->zero, "         ra", regs->ra);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         sp", regs->sp, "         gp", regs->gp);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         tp", regs->tp, "         s0", regs->s0);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         s1", regs->s1, "         a0", regs->a0);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         a1", regs->a1, "         a2", regs->a2);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         a3", regs->a3, "         a4", regs->a4);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         a5", regs->a5, "         a6", regs->a6);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         a7", regs->a7, "         s2", regs->s2);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         s3", regs->s3, "         s4", regs->s4);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         s5", regs->s5, "         s6", regs->s6);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         s7", regs->s7, "         int8_t", regs->int8_t);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         s9", regs->s9, "        s10", regs->s10);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "        s11", regs->s11, "         t0", regs->t0);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         t1", regs->t1, "         t2", regs->t2);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         t3", regs->t3, "         t4", regs->t4);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "         t5", regs->t5, "         t6", regs->t6);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "       sepc", regs->sepc, "    sstatus", regs->sstatus);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "    hstatus", regs->hstatus, "    sp_exec", regs->sp_exec);
}

/**
 * @brief 输出 VCPU 私有寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 *
 * @details 输出 ISA 字符串、htimedelta、客户机 CSR 以及嵌套虚拟化、
 *          浮点和 RVV 的私有状态。
 */
void cpu_vcpu_dump_private_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    int  rc;
    char isa[128];
    struct riscv_priv *private        = riscv_private(vcpu);
    struct riscv_guest_priv *gprivate = riscv_guest_private(vcpu->guest);

    rc                                = riscv_isa_populate_string(private->xlen, private->isa, isa, sizeof(isa));

    if (rc != 0) {
        vmm_cdev_printf(cdev, "Failed to populate ISA string\n");
        return;
    }

    vmm_cdev_printf(cdev, "\n");
    vmm_cdev_printf(cdev, "    %s=%s\n", "        isa", isa);
    vmm_cdev_printf(cdev, "\n");
#ifdef CONFIG_64BIT
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR "\n", " htimedelta", (ulong)gprivate->time_delta);
#else
    vmm_cdev_printf(
        cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", " htimedelta", (ulong)(gprivate->time_delta), "htimedeltah",
        (ulong)(gprivate->time_delta >> 32));
#endif
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "        hie", private->hie, "        hip", private->hip);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "       hvip", private->hvip, "   vsstatus", private->vsstatus);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "      vsatp", private->vsatp, "     vstvec", private->vstvec);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "  vsscratch", private->vsscratch, "      vsepc", private->vsepc);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "    vscause", private->vscause, "     vstval", private->vstval);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR "\n", " scounteren", private->scounteren);

    cpu_vcpu_nested_dump_regs(cdev, vcpu);

    cpu_vcpu_fp_dump_regs(cdev, vcpu);
    cpu_vcpu_rvv_dump_regs(cdev, vcpu);
}

/**
 * @brief 输出异常相关寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param scause 触发异常的 cause 值
 * @param stval 触发异常的 trap value
 * @param htval 嵌套虚拟化下的 trap value
 * @param htinst 嵌套虚拟化下的 trap 指令
 */
void cpu_vcpu_dump_exception_regs(vmm_char_device_t *cdev, uint64_t scause, uint64_t stval, uint64_t htval, uint64_t htinst)
{
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "     scause", scause, "      stval", stval);
    vmm_cdev_printf(cdev, "    %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "      htval", htval, "     htinst", htinst);
}

/**
 * @brief 输出 VCPU 的全部寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void arch_vcpu_regs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    cpu_vcpu_dump_general_regs(cdev, riscv_regs(vcpu));

    if (vcpu->is_normal) {
        cpu_vcpu_dump_private_regs(cdev, vcpu);
    }
}

/** @brief 陷入原因编号到可读名称的映射表 */
static const char trap_names[][32] = {
    [CAUSE_MISALIGNED_FETCH]         = "Misaligned Fetch Fault",
    [CAUSE_FETCH_ACCESS]             = "Fetch Access Fault",
    [CAUSE_ILLEGAL_INSTRUCTION]      = "Illegal Instruction Fault",
    [CAUSE_BREAKPOINT]               = "Breakpoint Fault",
    [CAUSE_MISALIGNED_LOAD]          = "Misaligned Load Fault",
    [CAUSE_LOAD_ACCESS]              = "Load Access Fault",
    [CAUSE_MISALIGNED_STORE]         = "Misaligned Store Fault",
    [CAUSE_STORE_ACCESS]             = "Store Access Fault",
    [CAUSE_USER_ECALL]               = "User Ecall",
    [CAUSE_SUPERVISOR_ECALL]         = "Supervisor Ecall",
    [CAUSE_VIRTUAL_SUPERVISOR_ECALL] = "Virtual Supervisor Ecall",
    [CAUSE_MACHINE_ECALL]            = "Machine Ecall",
    [CAUSE_FETCH_PAGE_FAULT]         = "Fetch Page Fault",
    [CAUSE_LOAD_PAGE_FAULT]          = "Load Page Fault",
    [CAUSE_STORE_PAGE_FAULT]         = "Store Page Fault",
    [CAUSE_FETCH_GUEST_PAGE_FAULT]   = "Fetch Guest Page Fault",
    [CAUSE_LOAD_GUEST_PAGE_FAULT]    = "Load Guest Page Fault",
    [CAUSE_VIRTUAL_INST_FAULT]       = "Virtual Instruction Fault",
    [CAUSE_STORE_GUEST_PAGE_FAULT]   = "Store Guest Page Fault",
};

/**
 * @brief 输出 VCPU 的陷入与嵌套虚拟化统计信息
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 */
void arch_vcpu_stat_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    int  i;
    bool have_traps = FALSE;

    for (i = 0; i < RISCV_PRIV_MAX_TRAP_CAUSE; i++) {
        if (riscv_stats_private(vcpu)->trap[i] == 0U) {
            continue;
        }

        vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", trap_names[i], riscv_stats_private(vcpu)->trap[i]);
        have_traps = TRUE;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (have_traps) {
        vmm_cdev_printf(cdev, "\n");
    }

    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Enter", riscv_stats_private(vcpu)->nested_enter);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Exit", riscv_stats_private(vcpu)->nested_exit);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Virtual Interrupt", riscv_stats_private(vcpu)->nested_vsirq);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested S-mode CSR Access", riscv_stats_private(vcpu)->nested_smode_csr_rmw);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested HS-mode CSR Access", riscv_stats_private(vcpu)->nested_hext_csr_rmw);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Load Guest Page Fault", riscv_stats_private(vcpu)->nested_load_guest_page_fault);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Store Guest Page Fault", riscv_stats_private(vcpu)->nested_store_guest_page_fault);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Fetch Guest Page Fault", riscv_stats_private(vcpu)->nested_fetch_guest_page_fault);
    vmm_cdev_printf(
        cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Redirect Load Guest Page Fault", riscv_stats_private(vcpu)->nested_redir_load_guest_page_fault);
    vmm_cdev_printf(
        cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Redirect Store Guest Page Fault", riscv_stats_private(vcpu)->nested_redir_store_guest_page_fault);
    vmm_cdev_printf(
        cdev, "%-40s: 0x%" PRIx64 "\n", "Nested Redirect Fetch Guest Page Fault", riscv_stats_private(vcpu)->nested_redir_fetch_guest_page_fault);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested HFENCE.VVMA Instruction", riscv_stats_private(vcpu)->nested_hfence_vvma);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested HFENCE.GVMA Instruction", riscv_stats_private(vcpu)->nested_hfence_gvma);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested HLV Instruction", riscv_stats_private(vcpu)->nested_hlv);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested HSV Instruction", riscv_stats_private(vcpu)->nested_hsv);
    vmm_cdev_printf(cdev, "%-40s: 0x%" PRIx64 "\n", "Nested SBI Ecall", riscv_stats_private(vcpu)->nested_sbi);
}
