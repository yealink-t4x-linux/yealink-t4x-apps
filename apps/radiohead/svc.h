// SPDX-License-Identifier: AGPL-3.0-or-later
/* svc: the radio service (RADIO-DESIGN.md). It owns the devices, modes, PTT
 * and the code plug, and speaks protocol version 1 to one UI over ui_fd.
 *
 * It runs on its own thread inside the RadioHead app for now, and touches nothing
 * of the app's but the sound and microphone rings. What it needs from the
 * phone (a serial port, the microphone switched on, where the sound goes)
 * it asks of the app's main thread over host_fd, in the same JSON lines:
 *
 *   service to host   {"type":"port_open","vid":1027,"pid":24597,"product":""}
 *                     {"type":"mic","on":true}     {"type":"route","route":"handset"}
 *                     {"type":"paused"}
 *   host to service   {"type":"port","ok":true}    with the port passed alongside
 *                     {"type":"port","ok":false,"code":"not_found"}
 *                     {"type":"ports_changed"}     {"type":"pause"}   {"type":"resume"}
 *
 * Split into its own process later, the service would get these from the
 * firmware instead, and ui_fd would be a Unix socket. */
#ifndef RADIO_SVC_H
#define RADIO_SVC_H

/* Returns when the UI goes away. */
int svc_main(int ui_fd, int host_fd, const char *codeplug_path);
#endif
