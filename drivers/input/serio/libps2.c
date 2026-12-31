/**
 * @file drivers/input/serio/libps2.c
 * @brief 中文简要说明
 */
/*
 * PS/2 driver library
 *
 * Copyright (c) 1999-2002 Vojtech Pavlik
 * Copyright (c) 2004 Dmitry Torokhov
 */

/*
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file libps2.c
 * @brief PS/2 协议收发辅助层：单字节发送、命令编排、超时收敛与响应字节排空
 *
 * @details 本文件是 PS/2 设备（键盘、鼠标、触摸板）的公共收发库，本身不直接操作
 *          硬件寄存器，而是把总线时序交给下层 serio 端口（i8042、ambakmi 等）完成，
 *          自己只负责协议层的组织工作。提供的能力分为三组：
 *          1) 单字节发送：ps2_sendbyte 发一个字节并等待设备的 ACK/NAK/ERR 应答，
 *             是命令序列里每一个字节的基础发送单元；
 *          2) 命令编排与加锁：ps2_begin_command、ps2_end_command 负责 ps2dev 级
 *             互斥锁，并在端口归属 i8042 时额外锁住控制器芯片；ps2_command 在此
 *             保护下调用 __ps2_command，后者按命令编码的高 4 位（待发参数字节数）
 *             与次高 4 位（待收响应字节数）驱动整条命令，并处理超时收敛；
 *          3) 超时与响应收敛：ps2_adjust_timeout 在收到命令响应的第 1 个字节后
 *             动态缩短剩余超时（复位命令与 Get ID 命令各有特殊判定），从而加快
 *             不存在第二响应字节的设备（鼠标）的命令完成；ps2_drain 用于排空设备
 *             即将上传的若干字节并丢弃。
 *          中断上下文侧的配套入口是 ps2_handle_ack、ps2_handle_response 和
 *          ps2_cmd_aborted：它们由端口驱动（如 i8042）在收到字节时调用，依据
 *          ps2dev 的 flags（PS2_FLAG_ACK、PS2_FLAG_CMD、PS2_FLAG_CMD1、
 *          PS2_FLAG_WAITID、PS2_FLAG_NAK）推进状态机，并通过 ps2dev->wait 唤醒
 *          阻塞在进程上下文的命令发起者。ps2_is_keyboard_id 给出已知键盘 ID
 *          集合的判定，ps2_init 完成 ps2dev 结构的初始化。
 *          本模块不注册自身的初始化与退出函数（MODULE_INIT、MODULE_EXIT 均为空），
 *          仅以导出符号的形式被上层驱动链接使用。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/input/serio/libps2.c
 */

#include <linux/delay.h>
#include <linux/i8042.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/serio.h>

#define DRIVER_DESC      "PS/2 driver library"

#define MODULE_DESC      DRIVER_DESC
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIO_IPRIORITY + 1)
#define MODULE_INIT      NULL
#define MODULE_EXIT      NULL

/**
 * @brief 向 PS/2 设备发送单个字节并等待其应答
 *
 * @details 处理流程：
 *          1) 在 serio_pause_rx（即关闭端口中断的自旋锁）保护下，把 ps2dev->nak
 *             预置为 1（默认失败语义）并置位 PS2_FLAG_ACK，声明"正在等待应答"，
 *             随后 serio_continue_rx 恢复接收；
 *          2) 调用 serio_write 把 byte 交给下层端口；只有写入成功（返回 0）时才在
 *             ps2dev->wait 上阻塞等待 PS2_FLAG_ACK 被中断侧清除，最长等待 timeout
 *             毫秒（由 msecs_to_jiffies 换算成 jiffies）；
 *          3) 再次暂停接收，清掉 PS2_FLAG_ACK，恢复接收，返回 -ps2dev->nak。
 *          设备回 ACK（0xfa）时 ps2_handle_ack 会把 nak 清 0，于是本函数返回 0；
 *          设备回 NAK（0xfe）或 ERR（0xfc）时 nak 被置为对应码值，返回其负值；
 *          超时未收到任何应答时 nak 保持初值 1，返回 -1。
 *          本函数不做重传：若某设备频繁需要重传，说明硬件本身应当被更换。
 *          由于内部会阻塞等待，只能从进程上下文调用。
 *
 * @param[in] ps2dev  目标 PS/2 设备，其 serio 字段指向实际承载波形的端口
 * @param[in] byte    要发出的 PS/2 命令字节或参数字节
 * @param[in] timeout 等待应答的超时时间，单位为毫秒，由调用方按命令语义给定
 * @return 0 表示设备已 ACK；-1 表示 serio_write 失败或超时未收到应答；
 *         其他负值是把设备返回的 NAK/ERR 码取负后的结果
 *
 * @note serio_write 失败时跳过等待，仅依靠预置为 1 的 nak 返回 -1，调用方无法区分
 *       "端口写入失败""超时""设备 NAK"三类故障；wait_event_timeout 的返回值（剩余
 *       时间）被丢弃。本函数不获取 ps2dev->cmd_mutex，命令序列的互斥完全依赖调用方
 *       通过 ps2_begin_command 持锁。属代码现状，本批仅登记不改。
 */

int ps2_sendbyte(struct ps2dev *ps2dev, unsigned char byte, int timeout)
{
    serio_pause_rx(ps2dev->serio);
    ps2dev->nak = 1;
    ps2dev->flags |= PS2_FLAG_ACK;
    serio_continue_rx(ps2dev->serio);

    if (serio_write(ps2dev->serio, byte) == 0) {
        wait_event_timeout(ps2dev->wait, !(ps2dev->flags & PS2_FLAG_ACK), msecs_to_jiffies(timeout));
    }

    serio_pause_rx(ps2dev->serio);
    ps2dev->flags &= ~PS2_FLAG_ACK;
    serio_continue_rx(ps2dev->serio);

    return -ps2dev->nak;
}

EXPORT_SYMBOL(ps2_sendbyte);

/**
 * @brief 开启一段 PS/2 命令序列：锁定设备互斥锁，必要时锁定 i8042 芯片
 *
 * @details 先以 mutex_lock 获取 ps2dev->cmd_mutex，保证同一物理设备上同时只有一条
 *          命令在跑；随后用 i8042_check_port_owner 判断该 serio 端口是否由 i8042
 *          驱动持有，是则再调用 i8042_lock_chip 锁住整个控制器芯片，避免多路复用
 *          （mux）端口上的并发探测互相打断。未启用 i8042 时，这两个辅助函数退化为
 *          空实现，本函数等效于单纯加设备锁。
 *
 * @param[in] ps2dev 待开启命令序列的 PS/2 设备
 *
 * @note 与上游 Linux 使用可中断加锁并向上返回错误码的写法不同，这里用的是不可中断
 *       的 mutex_lock，等待锁的进程无法响应信号，也没有失败返回路径。
 *       属代码现状，本批仅登记不改。
 */

void ps2_begin_command(struct ps2dev *ps2dev)
{
    mutex_lock(&ps2dev->cmd_mutex);

    if (i8042_check_port_owner(ps2dev->serio)) {
        i8042_lock_chip();
    }
}

EXPORT_SYMBOL(ps2_begin_command);

/**
 * @brief 结束一段 PS/2 命令序列：按开启时的逆序释放芯片锁与设备互斥锁
 *
 * @details 若端口归属 i8042（i8042_check_port_owner 为真），先调用 i8042_unlock_chip
 *          释放控制器芯片锁，再 mutex_unlock 释放 ps2dev->cmd_mutex，与
 *          ps2_begin_command 构成成对的进入/退出操作。二者必须严格配对，否则
 *          芯片锁或设备锁会被长期占用。
 *
 * @param[in] ps2dev 待结束命令序列的 PS/2 设备
 *
 * @note 本函数无条件解锁，不校验调用前是否真正持有过锁，也不检查互斥锁状态；
 *       不配对的调用（例如只调用 ps2_end_command）在当前实现中不会被发现。
 *       属代码现状，本批仅登记不改。
 */

void ps2_end_command(struct ps2dev *ps2dev)
{
    if (i8042_check_port_owner(ps2dev->serio)) {
        i8042_unlock_chip();
    }

    mutex_unlock(&ps2dev->cmd_mutex);
}

EXPORT_SYMBOL(ps2_end_command);

/**
 * @brief 排空设备即将上传的指定数量字节并全部丢弃
 *
 * @details 常用于设备刚完成复位或检测到线路上残留的字节。处理流程：
 *          1) maxbytes 若超过 ps2dev->cmdbuf 的容量（6 字节）则 WARN_ON 并截断为 6；
 *          2) ps2_begin_command 取锁；
 *          3) 在 serio_pause_rx 保护下把 ps2dev->flags 赋值为 PS2_FLAG_CMD、
 *             cmdcnt 赋值为 maxbytes，随后恢复接收；此后到达的字节会由
 *             ps2_handle_response 逆序存入 cmdbuf 并递减 cmdcnt；
 *          4) 在 ps2dev->wait 上等待 PS2_FLAG_CMD 被清除，最长 timeout 毫秒；
 *          5) ps2_end_command 释放锁。字节虽写入 cmdbuf，但没有任何读取方，
 *             因此效果等同于丢弃。
 *
 * @param[in] ps2dev   目标 PS/2 设备
 * @param[in] maxbytes 希望排空的字节数，超出 6 的部分会被截断
 * @param[in] timeout  等待这些字节到齐的超时时间，单位为毫秒
 *
 * @note 此处对 flags 是整体赋值而非按位或，会连带清掉 PS2_FLAG_NAK 等既有状态位；
 *       返回值为 void，字节是否在超时前排空完毕对调用方完全不可见。
 *       属代码现状，本批仅登记不改。
 */

void ps2_drain(struct ps2dev *ps2dev, int maxbytes, int timeout)
{
    if (maxbytes > sizeof(ps2dev->cmdbuf)) {
        WARN_ON(1);
        maxbytes = sizeof(ps2dev->cmdbuf);
    }

    ps2_begin_command(ps2dev);

    serio_pause_rx(ps2dev->serio);
    ps2dev->flags  = PS2_FLAG_CMD;
    ps2dev->cmdcnt = maxbytes;
    serio_continue_rx(ps2dev->serio);

    wait_event_timeout(ps2dev->wait, !(ps2dev->flags & PS2_FLAG_CMD), msecs_to_jiffies(timeout));

    ps2_end_command(ps2dev);
}

EXPORT_SYMBOL(ps2_drain);

/**
 * @brief 判断收到的 ID 字节是否属于已知键盘的标识
 *
 * @details 内部维护一张静态 ID 表，依次为：常规键盘 0xab、NCD Sun 键盘 0xac、
 *          Trust 键盘（转换模式）0x2b、Trust 键盘 0x5d、NMB SGI 键盘（转换模式）
 *          0x60、NMB SGI 键盘 0x47。用 memchr 在表内查找 id_byte，命中即认为
 *          Get ID 命令的第二响应字节来自键盘。
 *
 * @param[in] id_byte Get ID 命令返回的第二字节（设备 ID）
 * @return 找到匹配项时为非 0（memchr 结果不等于空指针），未命中返回 0
 */

int ps2_is_keyboard_id(char id_byte)
{
    static const char keyboard_ids[] = {
        0xab, /* Regular keyboards      */
        0xac, /* NCD Sun keyboard       */
        0x2b, /* Trust keyboard, translated */
        0x5d, /* Trust keyboard     */
        0x60, /* NMB SGI keyboard, translated */
        0x47, /* NMB SGI keyboard       */
    };

    return memchr(keyboard_ids, id_byte, sizeof(keyboard_ids)) != NULL;
}

EXPORT_SYMBOL(ps2_is_keyboard_id);

/**
 * @brief 收到命令响应的第 1 个字节后收敛剩余超时，加快命令完成
 *
 * @details 由 __ps2_command 在拿到响应首字节之后调用，此时 ps2dev->cmdbuf[1] 已存放
 *          首字节。按命令分三种处理：
 *          - PS2_CMD_RESET_BAT：设备已发出复位后的第 1 个响应字节，说明复位流程结束，
 *            把超时收敛到最多 100 毫秒对应的 jiffies；后续字节键盘会很快送上，鼠标
 *            则可能根本没有第 2 字节；
 *          - PS2_CMD_GETID：若 cmdbuf[1] 等于 0xaa，说明设备把 Get ID 当成鼠标请求
 *            只回了一个字节（例如 Microsoft Natural Elite 键盘），此时暂停接收、把
 *            flags 清零并返回 0 超时，让 atkbd 改用其它探测手段；紧接着再检查
 *            cmdbuf[1] 是否属于已知键盘 ID，不属于则同样暂停接收、把 flags 与 cmdcnt
 *            清零并返回 0 超时，因为端口后面接的不是键盘时不会有第 2 个 ID 字节；
 *          - 其它命令：不做调整，原样返回。
 *
 * @param[in] ps2dev  正在执行命令的 PS/2 设备，其 cmdbuf 已含响应首字节
 * @param[in] command 当前命令编码，用于区分复位与 Get ID 两类收敛策略
 * @param[in] timeout 剩余超时时间，单位为 jiffies（由 wait_event_timeout 的返回值
 *                    给出，而非毫秒）
 * @return 收敛后的剩余超时，单位为 jiffies；返回 0 表示让调用方立即结束等待，
 *         使本次命令按失败处理
 *
 * @note PS2_CMD_GETID 分支中 0xaa 判定块结束后并未跳出 switch，还会继续执行键盘 ID
 *       判定，两个块都会写 flags，后一块的赋值覆盖前一块；另外本函数直接改写
 *       ps2dev->flags 与 cmdcnt，未持 cmd_mutex，依赖调用方的命令序列锁。
 *       属代码现状，本批仅登记不改。
 */

static int ps2_adjust_timeout(struct ps2dev *ps2dev, int command, int timeout)
{
    switch (command) {
        case PS2_CMD_RESET_BAT:

            /*
             * Device has sent the first response byte after
             * reset command, reset is thus done, so we can
             * shorten the timeout.
             * The next byte will come soon (keyboard) or not
             * at all (mouse).
             */
            if (timeout > msecs_to_jiffies(100)) {
                timeout = msecs_to_jiffies(100);
            }

            break;

        case PS2_CMD_GETID:

            /*
             * Microsoft Natural Elite keyboard responds to
             * the GET ID command as it were a mouse, with
             * a single byte. Fail the command so atkbd will
             * use alternative probe to detect it.
             */
            if (ps2dev->cmdbuf[1] == 0xaa) {
                serio_pause_rx(ps2dev->serio);
                ps2dev->flags = 0;
                serio_continue_rx(ps2dev->serio);
                timeout = 0;
            }

            /*
             * If device behind the port is not a keyboard there
             * won't be 2nd byte of ID response.
             */
            if (!ps2_is_keyboard_id(ps2dev->cmdbuf[1])) {
                serio_pause_rx(ps2dev->serio);
                ps2dev->flags = ps2dev->cmdcnt = 0;
                serio_continue_rx(ps2dev->serio);
                timeout = 0;
            }

            break;

        default:
            break;
    }

    return timeout;
}

/**
 * @brief 在不持命令锁的前提下发送一条 PS/2 命令并收取其响应
 *
 * @details 命令编码的高 4 位（右移 12 位）给出需要跟随命令字节发送的参数字节数
 *          send，次高 4 位（右移 8 位）给出需要接收的响应字节数 receive，最低字节
 *          才是要发给设备的操作码。执行流程：
 *          1) 入参校验：receive 超过 ps2dev->cmdbuf 容量则 WARN_ON 并直接返回 -1；
 *             需要发参数却传入空 param 同样 WARN_ON 返回 -1；
 *          2) 暂停接收，把 flags 置为 PS2_FLAG_WAITID（仅当命令是 Get ID）或 0，
 *             cmdcnt 置为 receive；若同时要收响应且 param 有效，则把 param 的
 *             receive 个字节逆序预填进 cmdbuf；随后恢复接收；
 *          3) 用 ps2_sendbyte 发出操作码，复位命令（PS2_CMD_RESET_BAT）给 1000
 *             毫秒超时（有些 Synaptics 设备会先做复位再 ACK，应答到达很慢），其余
 *             命令给 200 毫秒；失败即跳到收尾；
 *          4) 依次用 ps2_sendbyte 发出 send 个参数字节，每个 200 毫秒，任一失败
 *             即跳到收尾；
 *          5) 复位命令等待 4000 毫秒、其它命令等待 500 毫秒，在 ps2dev->wait 上等
 *             PS2_FLAG_CMD1 清除，wait_event_timeout 的返回值（剩余 jiffies）被回存
 *             到 timeout；
 *          6) 若 cmdcnt 仍非 0 且首字节已到（PS2_FLAG_CMD1 已清），调用
 *             ps2_adjust_timeout 收敛剩余时间，再等待 PS2_FLAG_CMD 清除，收齐其余
 *             响应字节（ps2_handle_response 逆序写入 cmdbuf）；
 *          7) 若 param 有效，把 cmdbuf 中 receive 个字节逆序回读到 param；
 *          8) 若 cmdcnt 仍非 0，则判定命令未完成并跳到收尾；唯一例外是复位命令且
 *             只缺 1 字节（鼠标通常不回复位应答的第 2 字节），仍算成功；
 *          9) 收尾处暂停接收、把 flags 整体清零后恢复接收，返回 rc。
 *          只能从进程上下文调用；本函数不加 ps2dev->cmd_mutex，需要调用方自行用
 *          ps2_begin_command 与 ps2_end_command 包裹（ps2_command 即如此做）。
 *
 * @param[in]     ps2dev  目标 PS/2 设备
 * @param[in,out] param   作为入参时是命令参数字节数组，返回时被替换为收到的响应字节；
 *                        当命令需要发送参数（send 非 0）时不允许为 NULL，否则判为
 *                        非法入参直接返回 -1
 * @param[in]     command 完整命令编码，含操作码与收发字节数
 * @return 0 表示命令完成（允许复位命令缺 1 个响应字节）；-1 表示参数非法、发送
 *         失败、超时或响应字节未收齐
 *
 * @note receive 与无符号的 sizeof 比较，负数 receive 会被提升为大无符号数而漏过
 *       校验，后续赋值给 cmdcnt 时按无符号字符截断；send 最大为 15，但实现既不校验
 *       param 数组长度也不受 cmdbuf 限制，越界读取由调用方负责；收尾处把 flags 整体
 *       清零，会连带丢弃 PS2_FLAG_NAK 历史记录。属代码现状，本批仅登记不改。
 */

int __ps2_command(struct ps2dev *ps2dev, unsigned char *param, int command)
{
    int timeout;
    int send    = (command >> 12) & 0xf;
    int receive = (command >> 8) & 0xf;
    int rc      = -1;
    int i;

    if (receive > sizeof(ps2dev->cmdbuf)) {
        WARN_ON(1);
        return -1;
    }

    if (send && !param) {
        WARN_ON(1);
        return -1;
    }

    serio_pause_rx(ps2dev->serio);
    ps2dev->flags  = command == PS2_CMD_GETID ? PS2_FLAG_WAITID : 0;
    ps2dev->cmdcnt = receive;

    if (receive && param) {
        for (i = 0; i < receive; i++) {
            ps2dev->cmdbuf[(receive - 1) - i] = param[i];
        }
    }

    serio_continue_rx(ps2dev->serio);

    /*
     * Some devices (Synaptics) peform the reset before
     * ACKing the reset command, and so it can take a long
     * time before the ACK arrrives.
     */
    if (ps2_sendbyte(ps2dev, command & 0xff, command == PS2_CMD_RESET_BAT ? 1000 : 200)) {
        goto out;
    }

    for (i = 0; i < send; i++) {
        if (ps2_sendbyte(ps2dev, param[i], 200)) {
            goto out;
        }
    }

    /*
     * The reset command takes a long time to execute.
     */
    timeout = msecs_to_jiffies(command == PS2_CMD_RESET_BAT ? 4000 : 500);

    timeout = wait_event_timeout(ps2dev->wait, !(ps2dev->flags & PS2_FLAG_CMD1), timeout);

    if (ps2dev->cmdcnt && !(ps2dev->flags & PS2_FLAG_CMD1)) {

        timeout = ps2_adjust_timeout(ps2dev, command, timeout);
        wait_event_timeout(ps2dev->wait, !(ps2dev->flags & PS2_FLAG_CMD), timeout);
    }

    if (param) {
        for (i = 0; i < receive; i++) {
            param[i] = ps2dev->cmdbuf[(receive - 1) - i];
        }
    }

    if (ps2dev->cmdcnt && (command != PS2_CMD_RESET_BAT || ps2dev->cmdcnt != 1)) {
        goto out;
    }

    rc = 0;

out:
    serio_pause_rx(ps2dev->serio);
    ps2dev->flags = 0;
    serio_continue_rx(ps2dev->serio);

    return rc;
}

EXPORT_SYMBOL(__ps2_command);

/**
 * @brief 在设备命令锁的保护下执行一条 PS/2 命令，是命令发送的对外主入口
 *
 * @details 简单的加锁包装：先 ps2_begin_command 取 ps2dev->cmd_mutex（必要时再锁
 *          i8042 芯片），调用 __ps2_command 完成实际的字节收发与超时等待，随后
 *          ps2_end_command 释放锁。__ps2_command 的所有返回值语义原样透传。
 *          只能从进程上下文调用。
 *
 * @param[in]     ps2dev  目标 PS/2 设备
 * @param[in,out] param   作为入参时是命令参数字节数组，返回时被替换为收到的响应
 *                        字节；仅当命令既不发参数也不收响应时才可为 NULL，需要发
 *                        参数而 param 为空会被判为非法入参
 * @param[in]     command 完整命令编码（操作码加收发字节数）
 * @return 透传 __ps2_command 的结果：0 表示命令成功，-1 表示参数非法、发送失败、
 *         超时或响应未收齐
 */

int ps2_command(struct ps2dev *ps2dev, unsigned char *param, int command)
{
    int rc;

    ps2_begin_command(ps2dev);
    rc = __ps2_command(ps2dev, param, command);
    ps2_end_command(ps2dev);

    return rc;
}

EXPORT_SYMBOL(ps2_command);

/**
 * @brief 初始化 ps2dev 结构，把它与底层 serio 端口绑定
 *
 * @details 依次初始化命令互斥锁 cmd_mutex（保证同一设备一次只跑一条命令）、
 *          完成等待队列头 wait（中断侧唤醒进程侧的通道），最后把端口指针记录到
 *          ps2dev->serio。由上层 PS/2 设备驱动在探测阶段调用。
 *
 * @param[out] ps2dev 待初始化的 PS/2 设备结构
 * @param[in]  serio  该设备所连接的 serio 端口，之后所有收发都经它完成
 *
 * @note 只初始化锁、等待队列与端口指针，不重置 flags、cmdbuf、cmdcnt、nak，
 *       这些状态完全依赖调用方给出的已清零内存。属代码现状，本批仅登记不改。
 */

void ps2_init(struct ps2dev *ps2dev, struct serio *serio)
{
    mutex_init(&ps2dev->cmd_mutex);
    init_waitqueue_head(&ps2dev->wait);
    ps2dev->serio = serio;
}

EXPORT_SYMBOL(ps2_init);

/**
 * @brief 中断上下文入口：处理 PS/2 设备对刚发出字节的 ACK/NAK/ERR 应答
 *
 * @details 由端口驱动在收到字节且判定其为应答时调用，按 data 分派：
 *          - PS2_RET_ACK（0xfa）：把 nak 清 0，表示应答成功；
 *          - PS2_RET_NAK（0xfe）：置位 PS2_FLAG_NAK 并把 nak 记为 0xfe；
 *          - PS2_RET_ERR（0xfc）：仅当上一字节已被 NAK 过（PS2_FLAG_NAK 置位）时
 *            才清掉该位并把 nak 记为 0xfc，否则继续向下贯穿；
 *          - 0x00、0x03、0x04：这是不 ACK Get ID 命令的鼠标的兜底，只有当前处于
 *            PS2_FLAG_WAITID 才视作应答成功（nak 清 0），否则贯穿到 default；
 *          - default：不是应答字节，直接返回 0，交回调用方按普通数据字节处理。
 *          之后若 nak 为 0（应答成功）则清掉 PS2_FLAG_NAK，并在 cmdcnt 非 0（还有
 *          响应字节要收）时同时置位 PS2_FLAG_CMD 与 PS2_FLAG_CMD1；无论成功与否都
 *          清掉 PS2_FLAG_ACK、唤醒 ps2dev->wait。最后，若 data 不是纯 ACK，则把它
 *          继续当作响应字节交给 ps2_handle_response 处理。
 *
 * @param[in]     ps2dev 正在等待应答的 PS/2 设备
 * @param[in] data 端口收到的字节，作为应答码参与状态机判定，函数按值使用不写回
 * @return 1 表示该字节已按应答处理完毕；0 表示不是本库认识的应答，调用方需自行处理
 *
 * @note PS2_RET_ERR 分支在 PS2_FLAG_NAK 未置位时缺少 break，会贯穿进入鼠标 ID
 *       兜底分支乃至 default，从而让一次真实的错误应答被当作普通字节返回 0；
 *       兜底分支同样依赖贯穿才落到 default。本函数直接读写 ps2dev 状态而不持
 *       cmd_mutex，仅靠端口锁（serio_pause_rx）与调用上下文保证安全。
 *       属代码现状，本批仅登记不改。
 */

int ps2_handle_ack(struct ps2dev *ps2dev, unsigned char data)
{
    switch (data) {
        case PS2_RET_ACK:
            ps2dev->nak = 0;
            break;

        case PS2_RET_NAK:
            ps2dev->flags |= PS2_FLAG_NAK;
            ps2dev->nak = PS2_RET_NAK;
            break;

        case PS2_RET_ERR:
            if (ps2dev->flags & PS2_FLAG_NAK) {
                ps2dev->flags &= ~PS2_FLAG_NAK;
                ps2dev->nak = PS2_RET_ERR;
                break;
            }

        /*
         * Workaround for mice which don't ACK the Get ID command.
         * These are valid mouse IDs that we recognize.
         */
        case 0x00:
        case 0x03:
        case 0x04:
            if (ps2dev->flags & PS2_FLAG_WAITID) {
                ps2dev->nak = 0;
                break;
            }

        /* Fall through */
        default:
            return 0;
    }

    if (!ps2dev->nak) {
        ps2dev->flags &= ~PS2_FLAG_NAK;

        if (ps2dev->cmdcnt) {
            ps2dev->flags |= PS2_FLAG_CMD | PS2_FLAG_CMD1;
        }
    }

    ps2dev->flags &= ~PS2_FLAG_ACK;
    wake_up(&ps2dev->wait);

    if (data != PS2_RET_ACK) {
        ps2_handle_response(ps2dev, data);
    }

    return 1;
}

EXPORT_SYMBOL(ps2_handle_ack);

/**
 * @brief 中断上下文入口：保存设备对命令的响应字节并唤醒等待命令的进程
 *
 * @details 若 cmdcnt 非 0，先把 data 写入 cmdbuf 中 cmdcnt 减 1 后的下标（即响应
 *          字节按逆序存放，__ps2_command 回读时再做一次逆序还原）；接着若仍在等待
 *          首字节（PS2_FLAG_CMD1 置位）则清掉该标志，并在还有后续字节要收时唤醒
 *          ps2dev->wait，好让 ps2_adjust_timeout 尽早收敛剩余超时；最后若 cmdcnt
 *          已归零（响应收齐），清掉 PS2_FLAG_CMD 并再次唤醒等待者。
 *          供端口驱动在中断处理里调用，也可由 ps2_handle_ack 在收到非纯 ACK 字节时
 *          转调。
 *
 * @param[in] ps2dev 当前有命令在跑的 PS/2 设备
 * @param[in] data   设备上传的一个响应字节
 * @return 恒为 1，表示该字节已被本库接管处理
 *
 * @note cmdcnt 为 0（无命令在收响应）时到达的字节被直接丢弃，且返回码恒为 1 使调用
 *       方无法察觉丢弃；本函数也不校验 cmdbuf 边界，越界防护依赖 cmdcnt 自身不超过
 *       缓冲区容量。属代码现状，本批仅登记不改。
 */

int ps2_handle_response(struct ps2dev *ps2dev, unsigned char data)
{
    if (ps2dev->cmdcnt) {
        ps2dev->cmdbuf[--ps2dev->cmdcnt] = data;
    }

    if (ps2dev->flags & PS2_FLAG_CMD1) {
        ps2dev->flags &= ~PS2_FLAG_CMD1;

        if (ps2dev->cmdcnt) {
            wake_up(&ps2dev->wait);
        }
    }

    if (!ps2dev->cmdcnt) {
        ps2dev->flags &= ~PS2_FLAG_CMD;
        wake_up(&ps2dev->wait);
    }

    return 1;
}

EXPORT_SYMBOL(ps2_handle_response);

/**
 * @brief 中断上下文入口：端口上报命令被中止时让在途的发送或收包尽快失败
 *
 * @details 当底层端口检测到线路异常、超时或需要放弃当前传输时调用：
 *          1) 若仍在等待应答（PS2_FLAG_ACK 置位），把 nak 置 1，使 ps2_sendbyte
 *             醒来后返回 -1；
 *          2) 若仍在等待应答或等待命令响应（PS2_FLAG_ACK 或 PS2_FLAG_CMD 之一置位），
 *             唤醒 ps2dev->wait，让阻塞的进程上下文提前结束等待并按超时/失败处理；
 *          3) 最后用 flags 与 PS2_FLAG_NAK 相与，即除"上一次传输被 NAK"这一历史
 *             记录外清掉全部状态位（包括 PS2_FLAG_CMD1，因此不会遗留半截命令状态）。
 *
 * @param[in] ps2dev 当前传输被中止的 PS/2 设备
 *
 * @note 中止时不会主动把 cmdcnt 归零，cmdbuf 里可能残留上一段命令的部分响应；
 *       调用后等待方只能靠返回码与超时判定失败，拿不到具体中止原因。
 *       属代码现状，本批仅登记不改。
 */

void ps2_cmd_aborted(struct ps2dev *ps2dev)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ps2dev->flags & PS2_FLAG_ACK) {
        ps2dev->nak = 1;
    }

    if (ps2dev->flags & (PS2_FLAG_ACK | PS2_FLAG_CMD)) {
        wake_up(&ps2dev->wait);
    }

    /* reset all flags except last nack */
    ps2dev->flags &= PS2_FLAG_NAK;
}

EXPORT_SYMBOL(ps2_cmd_aborted);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
