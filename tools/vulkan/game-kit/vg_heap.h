/* The phone game's memory. Replaces malloc() for the whole program.
 *
 * On the phone a system call or a page fault waits behind the GPU, whose
 * service answers a draw only when it is finished. The C library gives large
 * blocks back to the system and asks for them again, and every 4 KB of the new
 * ones is a fault. Here freed blocks stay with the program, and vg_heap_warm()
 * prepares memory before the first frame, so a frame does neither. */
#pragma once
#include <stddef.h>
int vg_heap_stock(size_t size, int count); /* that many touched blocks of this size to the free ones, from any thread; the others can use the heap meanwhile */
void vg_heap_warm(size_t bytes);  /* have this much ready to hand out */
/* New memory that has been touched already: the first touch of a 4 KB page costs a
 * system call, and 300 KB of them cost a frame 12 ms. One thread with time to spare
 * calls vg_heap_ready() while vg_heap_low(); each call does 16 KB, and gives 0 when
 * nothing is left to do. 32 MB more are made when less than 8 MB are left, so a long
 * ride hardly ever has to: these system calls slow the other threads down too. */
int vg_heap_low(void);
int vg_heap_ready(void);
size_t vg_heap_taken(void);       /* bytes taken from the system so far */
