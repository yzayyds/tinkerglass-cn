#pragma once
struct usbdevfs_bulktransfer { unsigned ep, len, timeout; void *data; };
struct usbdevfs_urb { unsigned char type, endpoint; int status; unsigned flags; void *buffer; int buffer_length, actual_length; void *usercontext; };
enum { USBDEVFS_BULK = 1, USBDEVFS_CLAIMINTERFACE, USBDEVFS_SUBMITURB, USBDEVFS_DISCARDURB, USBDEVFS_REAPURBNDELAY, USBDEVFS_URB_TYPE_BULK, USBDEVFS_RELEASEINTERFACE };
