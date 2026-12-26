Public menu ABI declarations were audited against these exact CEF revisions:

- https://github.com/chromiumembedded/cef/blob/8219561/include/cef_menu_model.h
- https://github.com/chromiumembedded/cef/blob/8219561/include/cef_menu_model_delegate.h
- https://github.com/chromiumembedded/cef/blob/beff58dbc4d0fd12b3eafea8f5314ce22e649078/include/cef_menu_model.h
- https://github.com/chromiumembedded/cef/blob/beff58dbc4d0fd12b3eafea8f5314ce22e649078/include/cef_menu_model_delegate.h
- https://github.com/chromiumembedded/cef/blob/cf671c072925b27823a61181152f4f288e8e4306/include/cef_menu_model.h
- https://github.com/chromiumembedded/cef/blob/cf671c072925b27823a61181152f4f288e8e4306/include/cef_menu_model_delegate.h

The 8219561, beff58d and cf671c0 revisions have the same relevant method counts and order:
menu model 56, menu delegate 7, client 19, display handler 13, load handler 4,
browser 21 and frame 26. The CEF translator maps bool to int and reference
strings to cef_string_utf16_t pointers.

The menu integration uses CEF's published structure sizes as a runtime capability
contract. It requires only the prefix through `set_checked`, checks every method
it calls for executable memory, and accepts larger append-compatible structures.
It hooks the exported `cef_menu_model_create` factory and does not gate on CEF
version numbers. Metadata integration also attempts attachment on unknown CEF
versions, requiring task/factory exports and checking callback structure sizes.
The audited revisions above document the expected ABI rather than restricting
which versions may attach. Original delegate callbacks and references are
forwarded through a proxy without changing the original callback object.

Transferred callback arguments and factory ownership follow CEF's translator
rules: the incoming delegate's reference is consumed, the replacement is passed
with one transferred reference, and callback model arguments are consumed by
the forwarded callback or released locally when handled. Reference:

- https://github.com/chromiumembedded/cef/blob/8219561/libcef_dll/ctocpp/ctocpp_ref_counted.h
- https://github.com/chromiumembedded/cef/blob/8219561/libcef_dll/cpptoc/cpptoc_ref_counted.h

See LICENSE.txt for the CEF license. No CEF binary is redistributed.

Optional metadata bridge: public cef_client, cef_browser, cef_frame,
cef_display_handler and cef_load_handler declarations at the same revision.
The bridge preserves the original client and handler objects and intercepts
their callback function addresses with MinHook. Replacement C structures break
CEF's C++ wrapper identity when Spotify retrieves a browser's client again.
Unmodified callbacks retain their original arguments and reference transfers;
locally handled console messages consume the transferred browser reference.
Browser/load/display structure sizes are checked before interception. Callback
addresses come from the audited public method tables, without module offsets.

The metadata poll task uses the public cef_task_t/cef_post_task ABI from
https://github.com/chromiumembedded/cef/blob/8219561/include/cef_task.h and
https://github.com/chromiumembedded/cef/blob/cf671c072925b27823a61181152f4f288e8e4306/include/cef_task.h .
The UI queue has at most one outstanding task, with transferred CEF ownership.

CEF 158 revision 8900448 appends `GetInputHandler` to `CefClient` (API 15800),
growing the x64 C client from 192 to 200 bytes. The metadata bridge accepts
larger clients with the existing public prefix; display/load getter slots 4/14
and all other metadata interfaces retain their audited order and signatures:

- https://github.com/chromiumembedded/cef/blob/8900448/include/cef_client.h
- https://github.com/chromiumembedded/cef/blob/8900448/include/cef_display_handler.h
- https://github.com/chromiumembedded/cef/blob/8900448/include/cef_load_handler.h
- https://github.com/chromiumembedded/cef/blob/8900448/include/cef_browser.h
- https://github.com/chromiumembedded/cef/blob/8900448/include/cef_frame.h

Telemetry interception additionally audits CEF's 6778 generated C API/glue:

- https://github.com/chromiumembedded/cef/blob/6778/include/capi/cef_request_capi.h
- https://github.com/chromiumembedded/cef/blob/6778/include/capi/cef_client_capi.h
- https://github.com/chromiumembedded/cef/blob/6778/include/capi/cef_request_handler_capi.h
- https://github.com/chromiumembedded/cef/blob/6778/include/capi/cef_resource_request_handler_capi.h
- https://github.com/chromiumembedded/cef/blob/6778/libcef_dll/cpptoc/urlrequest_cpptoc.cc
- https://github.com/chromiumembedded/cef/blob/6778/libcef_dll/ctocpp/request_handler_ctocpp.cc

The member self pointer is borrowed; refptr callback parameters are transferred.
Cancellation consumes the same references as forwarding, and request strings are
freed with cef_string_userfree_utf16_free. Existing clients and nonnull handlers
retain their original object identity. Null handlers can receive a locally owned
public handler. Only documented prefix slots are used; missing capabilities leave
requests untouched and coverage partial. No CEF binary is redistributed.
