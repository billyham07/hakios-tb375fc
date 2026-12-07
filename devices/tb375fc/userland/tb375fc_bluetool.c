/* TB375FC BlueTool XPC shim inside libhakios.dylib.
 *
 * Reference: work/references/hakios-xnu-mtk-new origin/mtk:userland/src/inject.c (bluetool_serves).
 * iPadOS 16.5 bluetoothd asks com.apple.BlueTool to boot/init Broadcom firmware; our kernel
 * already powers on MT6897 CONNSYS BGFSYS + MT6637, so BlueTool answers success immediately.
 */
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Minimal private XPC declarations (same ABI as iOS 16.5 libSystem / libxpc). */
typedef void *xpc_object_t;
typedef xpc_object_t xpc_connection_t;
typedef void *xpc_type_t;
typedef void (^xpc_handler_t)(xpc_object_t object);

extern const struct _xpc_type_s _xpc_type_connection;
extern const struct _xpc_type_s _xpc_type_dictionary;
extern xpc_type_t xpc_get_type(xpc_object_t object);
extern xpc_connection_t xpc_connection_create_mach_service(const char *name, dispatch_queue_t targetq, uint64_t flags);
extern void xpc_connection_set_event_handler(xpc_connection_t connection, xpc_handler_t handler);
extern void xpc_connection_resume(xpc_connection_t connection);
extern void xpc_connection_send_message(xpc_connection_t connection, xpc_object_t message);
extern xpc_object_t xpc_dictionary_create_reply(xpc_object_t original);
extern void xpc_dictionary_set_int64(xpc_object_t xdict, const char *key, int64_t value);
extern void xpc_dictionary_set_string(xpc_object_t xdict, const char *key, const char *string);
extern char *xpc_copy_description(xpc_object_t object);
extern void xpc_release(xpc_object_t object);

void
tb375fc_bluetool_serves(void)
{
    xpc_connection_t listener = xpc_connection_create_mach_service("com.apple.BlueTool", NULL, 1 /* LISTENER */);
    fprintf(stderr, "tb375fc-bt: BlueTool: serving com.apple.BlueTool (MT6637 ready in kernel)\n");
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != &_xpc_type_connection) return;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
            if (xpc_get_type(message) != &_xpc_type_dictionary) return;
            char *desc = xpc_copy_description(message);
            fprintf(stderr, "tb375fc-bt: BlueTool: req %s\n", desc ? desc : "(null)");
            if (desc) free(desc);
            xpc_object_t reply = xpc_dictionary_create_reply(message);
            if (reply) {
                xpc_dictionary_set_int64(reply, "result", 0);
                xpc_dictionary_set_int64(reply, "manufacturer", 15); /* Broadcom = 15 so bluetoothd proceeds */
                xpc_dictionary_set_string(reply, "firmware", "MT6637");
                xpc_dictionary_set_string(reply, "output", "");
                xpc_connection_send_message(peer, reply);
                xpc_release(reply);
            }
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    dispatch_main();
}
