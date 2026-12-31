/**
 * @file libs/include/libs/libsort.h
 * @brief 中文简要说明
 */

#ifndef __LIBSORT_H_
#define __LIBSORT_H_

#include <libs/list.h>
#include <vmm_stdio.h>

/* A fast, small, non-recursive O(nlog n) sort from Linux
 * kernel for portability */
void simple_sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void (*swap)(void *, void *, int));

/** Sort array using smoothsort.
 *
 * Sort @a N elements from array @a base starting with index @a r with smoothsort.
 *
 * @param base  pointer to array
 * @param r     lowest index to sort
 * @param N     number of elements to sort
 * @param less  comparison function returning nonzero if m[a] < m[b]
 * @param swap  swapper function exchanging elements m[a] and m[b]
 */
int libsort_smoothsort(void *base, size_t r, size_t N, int (*less)(void *m, size_t a, size_t b), void (*swap)(void *m, size_t a, size_t b));

/**
 * list_sort - sort a list
 * @priv: private data, opaque to list_sort(), passed to @cmp
 * @head: the list to sort
 * @cmp: the elements comparison function
 *
 * This function implements "merge sort", which has O(nlog(n))
 * complexity.
 *
 * The comparison function @cmp must return a negative value if @a
 * should sort before @b, and a positive value if @a should sort after
 * @b. If @a and @b are equivalent, and their original relative
 * ordering is to be preserved, @cmp must return 0.
 */
void list_mergesort(void *private, double_list_t *head, int (*cmp)(void *private, double_list_t *a, double_list_t *b));
#endif
