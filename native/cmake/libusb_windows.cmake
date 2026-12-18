# libusb for Windows (MinGW), built from third_party/libusb as a static library with its WinUSB backend, plus a
# pkg-config file so devourer's pkg_check_modules(libusb-1.0) finds its headers (as cmake/libusb_android.cmake).
# The adapter needs Microsoft's WinUSB driver on it (Zadig).
set(_lu ${KEPYUR_ROOT}/third_party/libusb)

# WinUSB RAW_IO on every IN endpoint. Without it WinUSB hands the reads queued on a pipe to the USB stack one at
# a time, so the hundreds of reads wifi-sdr keeps posted do not help: the gaps between them cost 40 MS/s its
# deadlines (the chip skips every other bank). With it they all go down at once. RAW_IO wants each read a whole
# number of max-size packets: wifi-sdr's are 16 KiB. libusb 1.0.29 has no option for it, so the one file is
# patched into the build directory (the submodule is left as it is).
set(_winusb_src ${_lu}/libusb/os/windows_winusb.c)
set(_winusb_out ${CMAKE_BINARY_DIR}/libusb-patched/windows_winusb.c)
file(READ ${_winusb_src} _w)
set(_anchor "			usbi_dbg(HANDLE_CTX(dev_handle), \"failed to enable AUTO_CLEAR_STALL for endpoint %02X\", endpoint_address);\n")
string(FIND "${_w}" "${_anchor}" _at)
if(_at EQUAL -1)
  message(FATAL_ERROR "libusb_windows.cmake: the RAW_IO patch no longer fits ${_winusb_src}")
endif()
string(REPLACE "${_anchor}" "${_anchor}
		/* kepyur: RAW_IO on IN endpoints (native/cmake/libusb_windows.cmake) */
		if ((endpoint_address & LIBUSB_ENDPOINT_IN) && sub_api == SUB_API_WINUSB) {
			if (!WinUSBX[sub_api].SetPipePolicy(winusb_handle, endpoint_address, RAW_IO, sizeof(UCHAR), &policy))
				usbi_warn(HANDLE_CTX(dev_handle), \"failed to enable RAW_IO for endpoint %02X\", endpoint_address);
			else
				usbi_dbg(HANDLE_CTX(dev_handle), \"RAW_IO on for endpoint %02X\", endpoint_address);
		}
" _w "${_w}")
file(CONFIGURE OUTPUT ${_winusb_out} CONTENT "${_w}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_winusb_src})

# The I/O completion thread (one per libusb context) takes every WinUSB read the adapter finishes, ~24k a second
# per adapter at 40 MS/s. libusb leaves it at normal priority, under every DSP thread (highest): with two HDZero
# watches those took its core and the reads were not reposted in time (the chip drops banks). Time critical, as
# the usb stream thread it feeds; it only moves transfers, so it cannot starve anyone.
set(_common_src ${_lu}/libusb/os/windows_common.c)
set(_common_out ${CMAKE_BINARY_DIR}/libusb-patched/windows_common.c)
file(READ ${_common_src} _c)
set(_canchor "	priv->completion_port_thread = (HANDLE)_beginthreadex(NULL, 0, windows_iocp_thread, ctx, 0, NULL);")
string(FIND "${_c}" "${_canchor}" _at)
if(_at EQUAL -1)
  message(FATAL_ERROR "libusb_windows.cmake: the IOCP priority patch no longer fits ${_common_src}")
endif()
string(REPLACE "${_canchor}" "${_canchor}
	/* kepyur: completion thread above the DSP threads (native/cmake/libusb_windows.cmake) */
	if (priv->completion_port_thread != NULL)
		SetThreadPriority(priv->completion_port_thread, THREAD_PRIORITY_TIME_CRITICAL);" _c "${_c}")

# Batch WinUSB IOCP completions with GetQueuedCompletionStatusEx (up to 32 per syscall) to cut kernel transitions
# and lock traffic on 20-40 MS/s streams (item 3.2 in docs/WINDOWS-IMPROVEMENTS.md).
set(_iocp_old "	while (true) {
		overlapped = NULL;
		if (!GetQueuedCompletionStatus(iocp, &num_bytes, &completion_key, &overlapped, INFINITE) && (overlapped == NULL)) {
			usbi_err(ctx, \"GetQueuedCompletionStatus failed: %s\", windows_error_str(0));
			break;
		}

		if (overlapped == NULL) {
			// Signal to quit
			if (completion_key != (ULONG_PTR)ctx)
				usbi_err(ctx, \"program assertion failed - overlapped is NULL\");
			break;
		}

		// Find the transfer associated with the OVERLAPPED that just completed.
		// If we cannot find a match, the I/O operation originated from outside of libusb
		// (e.g. within libusbK) and we need to ignore it.
		dev_handle = (struct libusb_device_handle *)completion_key;

		found = false;
		transfer_priv = NULL;

		// Issue 912: lock opened device handles in context to search the current device handle
		// to avoid accessing unallocated memory after device has been closed
		usbi_mutex_lock(&ctx->open_devs_lock);
		for_each_open_device(ctx, opened_device_handle) {
			if (dev_handle == opened_device_handle) {
				handle_priv = usbi_get_device_handle_priv(dev_handle);

				usbi_mutex_lock(&dev_handle->lock);
				list_for_each_entry(transfer_priv, &handle_priv->active_transfers, list, struct windows_transfer_priv) {
					if (overlapped == &transfer_priv->overlapped) {
						// This OVERLAPPED belongs to us, remove the transfer from the device handle's list
						list_del(&transfer_priv->list);
						found = true;
						break;
					}
				}
				usbi_mutex_unlock(&dev_handle->lock);
			}
		}
		usbi_mutex_unlock(&ctx->open_devs_lock);

		if (!found) {
			usbi_dbg(ctx, \"ignoring overlapped %p for handle %p\",
				 overlapped, dev_handle);
			continue;
		}

		itransfer = TRANSFER_PRIV_TO_USBI_TRANSFER(transfer_priv);
		struct libusb_transfer *transfer = USBI_TRANSFER_TO_LIBUSB_TRANSFER(itransfer);
		usbi_dbg(ctx, \"transfer %p completed, length %lu\",
			 transfer, ULONG_CAST(num_bytes));
		usbi_signal_transfer_completion(itransfer);
	}")
string(FIND "${_c}" "${_iocp_old}" _iocp_at)
if(_iocp_at EQUAL -1)
  message(FATAL_ERROR "libusb_windows.cmake: the IOCP batching patch no longer fits ${_common_src}")
endif()
set(_iocp_new "	/* kepyur: batched IOCP completions via GetQueuedCompletionStatusEx (native/cmake/libusb_windows.cmake) */
	OVERLAPPED_ENTRY entries[32];
	ULONG count = 0;
	(void)num_bytes; (void)completion_key; (void)overlapped; (void)found; (void)itransfer;
	while (true) {
		if (!GetQueuedCompletionStatusEx(iocp, entries, 32, &count, INFINITE, FALSE)) {
			usbi_err(ctx, \"GetQueuedCompletionStatusEx failed: %s\", windows_error_str(0));
			break;
		}

		bool quit = false;
		struct usbi_transfer *done[32];
		ULONG n_done = 0;
		struct libusb_device_handle *locked_handle = NULL;

		usbi_mutex_lock(&ctx->open_devs_lock);
		for (ULONG i = 0; i < count; i++) {
			OVERLAPPED *ov = entries[i].lpOverlapped;
			if (ov == NULL) {
				if (entries[i].lpCompletionKey != (ULONG_PTR)ctx)
					usbi_err(ctx, \"program assertion failed - overlapped is NULL\");
				quit = true;
				continue;
			}
			dev_handle = (struct libusb_device_handle *)entries[i].lpCompletionKey;
			if (dev_handle != locked_handle) {
				if (locked_handle != NULL) {
					usbi_mutex_unlock(&locked_handle->lock);
					locked_handle = NULL;
				}
				for_each_open_device(ctx, opened_device_handle) {
					if (dev_handle == opened_device_handle) {
						usbi_mutex_lock(&dev_handle->lock);
						locked_handle = dev_handle;
						break;
					}
				}
			}
			if (locked_handle == NULL) {
				usbi_dbg(ctx, \"ignoring overlapped %p for handle %p\", ov, dev_handle);
				continue;
			}
			handle_priv = usbi_get_device_handle_priv(locked_handle);
			list_for_each_entry(transfer_priv, &handle_priv->active_transfers, list, struct windows_transfer_priv) {
				if (ov == &transfer_priv->overlapped) {
					list_del(&transfer_priv->list);
					done[n_done++] = TRANSFER_PRIV_TO_USBI_TRANSFER(transfer_priv);
					break;
				}
			}
		}
		if (locked_handle != NULL)
			usbi_mutex_unlock(&locked_handle->lock);
		usbi_mutex_unlock(&ctx->open_devs_lock);

		if (n_done > 0) {
			usbi_mutex_lock(&ctx->event_data_lock);
			unsigned int event_flags = ctx->event_flags;
			ctx->event_flags |= USBI_EVENT_TRANSFER_COMPLETED;
			for (ULONG i = 0; i < n_done; i++) {
				if (done[i]->dev)
					list_add_tail(&done[i]->completed_list, &ctx->completed_transfers);
			}
			if (!event_flags)
				usbi_signal_event(&ctx->event);
			usbi_mutex_unlock(&ctx->event_data_lock);
		}

		if (quit)
			break;
	}")
string(REPLACE "${_iocp_old}" "${_iocp_new}" _c "${_c}")
file(CONFIGURE OUTPUT ${_common_out} CONTENT "${_c}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_common_src})

add_library(usb-1.0-static STATIC
  ${_lu}/libusb/core.c ${_lu}/libusb/descriptor.c ${_lu}/libusb/hotplug.c ${_lu}/libusb/io.c
  ${_lu}/libusb/strerror.c ${_lu}/libusb/sync.c
  ${_lu}/libusb/os/events_windows.c ${_lu}/libusb/os/threads_windows.c
  ${_common_out} ${_lu}/libusb/os/windows_usbdk.c ${_winusb_out})
target_include_directories(usb-1.0-static PRIVATE ${CMAKE_CURRENT_LIST_DIR}/libusb_windows ${_lu}/libusb/os
  ${_lu}/libusb)
target_include_directories(usb-1.0-static PUBLIC ${_lu}/libusb)
target_compile_options(usb-1.0-static PRIVATE -w)

# devourer includes <libusb-1.0/libusb.h> on MinGW (<libusb.h> only on Android, MSVC and macOS)
set(_inc ${CMAKE_BINARY_DIR}/libusb-include)
file(WRITE ${_inc}/libusb-1.0/libusb.h "#include \"${_lu}/libusb/libusb.h\"\n")
target_include_directories(usb-1.0-static PUBLIC ${_inc})

set(_pcdir ${CMAKE_BINARY_DIR}/pkgconfig)
file(MAKE_DIRECTORY ${_pcdir})
file(WRITE ${_pcdir}/libusb-1.0.pc
"Name: libusb-1.0\nDescription: libusb (kepyur, built in-tree for Windows)\nVersion: 1.0.29\nLibs:\nCflags: -I${_lu}/libusb -I${_inc}\n")
set(ENV{PKG_CONFIG_LIBDIR} ${_pcdir})
set(ENV{PKG_CONFIG_PATH} ${_pcdir})
set(ENV{PKG_CONFIG_SYSROOT_DIR} "")
