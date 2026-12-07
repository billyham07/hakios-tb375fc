/* TB375FC touch event ABI (/dev/tbtouch0), shared by the XNU driver and the PID1 test. */
#ifndef TB375FC_TOUCH_H
#define TB375FC_TOUCH_H
#ifndef KERNEL
#include <stdint.h>
#endif
/* One finger record of an NT36532 event: status 1 down, 2 move, 0 up (reported once when a
 * finger that was down is no longer in the frame). x 0..1839, y 0..2943 (portrait panel pixels,
 * from the firmware's 16-bit 1/10-pixel coordinates). width is not reported by this firmware (0). */
struct tb_touch_event { uint32_t version, sequence, id, status, x, y, width, pressure; };
#define TB_TOUCH_VERSION 1u
#endif
