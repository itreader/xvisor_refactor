/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cpu_elf.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief implementation of CPU specific elf functions
 */

#include <libs/elf.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/**
 * @brief 检查 ARM ELF 模块头部是否合法
 *
 * @param x 指向 ELF32 头部的指针
 *
 * @return 合法返回 1；非 ARM 可执行文件、入口地址未 4 字节对齐或
 *         ABI 未知时返回 0
 */
int arch_elf_check_hdr(const struct elf32_hdr *x)
{
    /* Make sure it's an ARM executable */
    if (x->e_machine != EM_ARM) {
        return 0;
    }

    /* Make sure the entry address is reasonable */
    if (x->e_entry & 3) {
        return 0;
    }

    /* Don't allow unknown ABI */
    if ((x->e_flags & EF_ARM_EABI_MASK) == EF_ARM_EABI_UNKNOWN) {
        return 0;
    }

    return 1;
}

/**
 * @brief 应用 ARM ELF 模块的普通重定位
 *
 * @param sechdrs 节头表基址（按索引直接寻址各节）
 * @param strtab 符号字符串表
 * @param symindex 符号表所在节的索引
 * @param relindex 重定位信息所在节的索引
 * @param mod 目标模块（用于打印错误信息）
 *
 * @return 成功返回 0；符号偏移非法、重定位越界、跳转范围超限或
 *         遇到未知重定位类型时返回 VMM_ERR_NOEXEC
 *
 * @details 遍历重定位节中的每个 Elf32_Rel 表项，支持 R_ARM_NONE、
 *          R_ARM_ABS32、R_ARM_PC24/CALL/JUMP24、R_ARM_V4BX、
 *          R_ARM_PREL31 及 MOVW/MOVT 等类型。
 */
int arch_elf_apply_relocate(struct elf32_shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relindex, vmm_module_t *mod)
{
    struct elf32_shdr *symsec = sechdrs + symindex;
    struct elf32_shdr *relsec = sechdrs + relindex;
    struct elf32_shdr *dstsec = sechdrs + relsec->sh_info;
    struct elf32_rel  *rel    = (void *)relsec->sh_addr;
    uint32_t           i;

    for (i = 0; i < relsec->sh_size / sizeof(Elf32_Rel); i++, rel++) {
        virtual_addr_t    loc;
        struct elf32_sym *sym;
        const char       *symname;
        int32_t           offset;

        offset = ELF32_R_SYM(rel->r_info);

        if ((offset < 0) || (offset > (symsec->sh_size / sizeof(Elf32_Sym)))) {
            vmm_printf(
                "%s: section %u reloc %u: "
                "bad relocation sym offset\n",
                mod->name, relindex, i);
            return VMM_ERR_NOEXEC;
        }

        sym     = ((Elf32_Sym *)symsec->sh_addr) + offset;
        symname = strtab + sym->st_name;

        if (((int32_t)rel->r_offset < 0) || (rel->r_offset > dstsec->sh_size - sizeof(uint32_t))) {
            vmm_printf(
                "%s: section %u reloc %u sym '%s': out of "
                "bounds relocation, offset %d size %u\n",
                mod->name, relindex, i, symname, rel->r_offset, dstsec->sh_size);
            return VMM_ERR_NOEXEC;
        }

        loc = dstsec->sh_addr + rel->r_offset;

        switch (ELF32_R_TYPE(rel->r_info)) {
            case R_ARM_NONE:
                /* ignore */
                break;

            case R_ARM_ABS32:
                *(uint32_t *)loc += sym->st_value;
                break;

            case R_ARM_PC24:
            case R_ARM_CALL:
            case R_ARM_JUMP24:
                offset = (*(uint32_t *)loc & 0x00ffffff) << 2;

                if (offset & 0x02000000) {
                    offset -= 0x04000000;
                }

                offset += sym->st_value - loc;

                if (offset & 3 || offset <= (int32_t)0xfe000000 || offset >= (int32_t)0x02000000) {
                    vmm_printf(
                        "%s: section %u reloc %u sym '%s': "
                        "relocation %u out of range (%" PRIADDR " -> %#x)\n",
                        mod->name, relindex, i, symname, ELF32_R_TYPE(rel->r_info), loc, sym->st_value);
                    return VMM_ERR_NOEXEC;
                }

                offset >>= 2;

                *(uint32_t *)loc &= 0xff000000;
                *(uint32_t *)loc |= offset & 0x00ffffff;
                break;

            case R_ARM_V4BX:
                /* Preserve Rm and the condition code. Alter
                 * other bits to re-code instruction as
                 * MOV PC,Rm.
                 */
                *(uint32_t *)loc &= 0xf000000f;
                *(uint32_t *)loc |= 0x01a0f000;
                break;

            case R_ARM_PREL31:
                offset           = *(uint32_t *)loc + sym->st_value - loc;
                *(uint32_t *)loc = offset & 0x7fffffff;
                break;

            case R_ARM_MOVW_ABS_NC:
            case R_ARM_MOVT_ABS:
                offset = *(uint32_t *)loc;
                offset = ((offset & 0xf0000) >> 4) | (offset & 0xfff);
                offset = (offset ^ 0x8000) - 0x8000;

                offset += sym->st_value;

                if (ELF32_R_TYPE(rel->r_info) == R_ARM_MOVT_ABS) {
                    offset >>= 16;
                }

                *(uint32_t *)loc &= 0xfff0f000;
                *(uint32_t *)loc |= ((offset & 0xf000) << 4) | (offset & 0x0fff);
                break;

            default:
                vmm_printf("%s: unknown relocation: %u\n", mod->name, ELF32_R_TYPE(rel->r_info));
                return VMM_ERR_NOEXEC;
        }
    }

    return 0;
}

/**
 * @brief 应用 ARM ELF 模块的附加（ RELA 型）重定位
 *
 * @param sechdrs 节头表（未使用）
 * @param strtab 符号字符串表（未使用）
 * @param symindex 符号表节索引（未使用）
 * @param relsec 附加重定位节索引（未使用）
 * @param mod 目标模块（用于打印错误信息）
 *
 * @return 恒返回 VMM_ERR_NOEXEC
 *
 * @details arm32ve 平台不支持 RELA 型附加重定位，仅打印提示。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int arch_elf_apply_relocate_add(Elf32_Shdr *sechdrs, const char *strtab, uint32_t symindex, uint32_t relsec, vmm_module_t *mod)
{
    vmm_printf("module %s: ADD RELOCATION unsupported\n", mod->name);
    return VMM_ERR_NOEXEC;
}
