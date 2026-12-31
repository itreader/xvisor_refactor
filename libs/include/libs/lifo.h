/**
 * @file libs/include/libs/lifo.h
 * @brief 中文简要说明
 */

#ifndef __LIFO_H__
#define __LIFO_H__

#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** LIFO representation */
struct lifo {
    void          *elements;
    uint32_t       element_size;
    uint32_t       element_count;
    vmm_spinlock_t lock;
    uint32_t       head_pos;
    uint32_t       avail_count;
};

/** Alloc a new LIFO */
struct lifo *lifo_alloc(uint32_t element_size, uint32_t element_count);

/** Free a LIFO */
int lifo_free(struct lifo *l);

/** Check if LIFO is empty */
bool lifo_isempty(struct lifo *l);

/** Check if LIFO is full */
bool lifo_isfull(struct lifo *l);

/** Enqueue an element to LIFO
 *  @returns TRUE on success and FALSE on failure
 */
bool lifo_enqueue(struct lifo *l, void *src, bool overwrite);

/** Dequeue an element from LIFO
 *  @returns TRUE on success and FALSE on failure
 */
bool lifo_dequeue(struct lifo *l, void *dst);

/** Get element from given logical index
 *  @returns TRUE on success and FALSE on failure
 */
bool lifo_getelement(struct lifo *l, uint32_t index, void *dst);

/** Get count of available elements */
uint32_t lifo_avail(struct lifo *l);

#endif /* __LIFO_H__ */
