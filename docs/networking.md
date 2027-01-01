# Networking Stack Guide

This document captures the networking work that landed in the v0.8 beta 1-3 milestones. It covers the new driver stack, socket interface, shell commands, and diagnostic tooling so you can exercise Ethernet and ICMP from a development build.

## Boot & Device Bring-Up

- The kernel now calls `net_init()` during boot to reset the core tables, start the raw socket subsystem, and announce readiness through the log buffer.
- `e1000_driver_init()` probes the PCI bus for any Intel 8254x controller, enables MMIO + bus mastering, and exposes the NIC as `net0` in the device manager.
- On a successful probe the driver registers a single logical interface (`eth0`) with the network core, wiring up transmit and poll callbacks.
- The RX ring returns each consumed descriptor to the NIC with `RDT = consumed index`. Writing the next head index instead stalls RX after the first frame and causes DHCP timeouts.
- The `netd` service runs DHCP once at boot, so `eth0` has an IPv4 address, gateway, and DNS server before the browser or shell needs them. The HTTP path also runs DHCP on first use if no lease is installed yet.
- The shell banner still reports v0.8 b2, but the stack survives warm boots because descriptor rings and buffers are reinitialized on every bring-up.

## Packet Flow Architecture

1. Incoming frames reach the e1000 RX ring and are pushed into the network core through `net_receive_frame()`.
2. `ethernet_process_frame()` inspects the ethertype and dispatches to:
   - `arp_receive()` for address resolution traffic.
   - `ipv4_receive()` for layer 3 payloads.
3. IPv4 understands ICMP (type 1), UDP (17), and TCP (6), forwarding to `icmp_receive()`, `udp_receive()`, and `tcp_receive()`.
4. Echo requests provoke an immediate reply; echo responses are recorded for later retrieval by the shell ping helper.
5. Outbound traffic follows the reverse path: ICMP/UDP/TCP → IPv4 (where ARP resolution and gateway routing are enforced) → Ethernet → e1000 transmit ring.

The ARP layer maintains an eight-entry cache per device with a 120 s TTL. It opportunistically updates on any ARP packet and on any inbound IPv4 packet, and falls back to broadcast resolution when a mapping is missing. Off-link destinations are sent to the gateway MAC (IP dst unchanged).

Above IPv4 sit three client protocols, all single-shot and polled like ping:

- **UDP** (`kernel/udp.c`): one pending datagram in a page-allocated buffer.
- **DHCP** (`kernel/dhcp.c`): broadcast DISCOVER → REQUEST, installs address/netmask/gateway/DNS from the ACK.
- **DNS** (`kernel/dns.c`): A-record queries (compression-aware parser) with an 8-entry cache honouring record TTLs (clamped 60 s–1 h).
- **TCP** (`kernel/tcp.c`): single client connection — active open with SYN retransmit, cumulative ACKs with retransmission, in-order reassembly into a 32 KiB page-allocated receive buffer, FIN handling.
- **HTTP/1.0** (`kernel/http.c`): `GET` with `Connection: close`, status/header parsing (`Content-Length`, chunked dechunking, `Cache-Control: max-age`), and a 4-entry response cache (8 KiB bodies, page-allocated). Network buffers are allocated through the paging allocator (`paging_alloc_pages`), so their footprint is tracked in whole pages (`net cache` reports it).

## Raw Socket Interface

- `net_open()` returns a lightweight handle that is permanently tied to the first registered interface.
- Each socket buffers up to eight frames of at most 1600 bytes. Overruns drop the oldest frame to keep the queue alive.
- `net_send()` pushes raw Ethernet payloads through the device transmit callback.
- `net_recv()` is non-blocking: it copies the next buffered frame or returns `0` if none are available. Oversized buffers are rejected so callers can retry with a larger destination.
- `net_close()` clears ownership and releases the queue.

Use this API for quick experiments in kernel modules without having to talk directly to the driver rings.

## Ring 3 Network Syscalls

Native PMD apps cannot use the raw socket API directly. Two syscalls expose a safe slice of the kernel stack:

- `SYS_PMD_NET_HTTP` (`pmd_net_http`): HTTP/1.0 GET with up to two HTTP redirects. HTTPS is rejected with `PMD_NET_ERR_HTTPS`; a redirect to HTTPS returns `PMD_NET_ERR_REDIRECT`. It copies the body into a validated user buffer and optionally returns the HTTP status.
- `SYS_PMD_NET_INFO` (`pmd_net_info`): writes interface/MAC/link/IP/netmask/gateway/DNS/DHCP status text. The browser `about:sys` page and `net list` use the same information.

The browser (`apps/browser.c`) uses `pmd_net_http` for `http://` URLs. Bare hostnames like `example.com` default to `http://`. HTTPS URLs show a clear message because TLS is not implemented.

## Shell Tooling (`net` Command)

| Subcommand | Description |
|------------|-------------|
| `net help` | Prints the subcommand summary. |
| `net list` | Lists registered interfaces with MAC, link, IPv4, gateway, DNS, and DHCP state. |
| `net poll [n\|watch]` | Manually services RX/TX queues. `watch` loops (≤64 iterations) until no work remains. |
| `net arp <ipv4>` | Queries or triggers ARP resolution against the default interface. |
| `net ping <ipv4> [count]` | Sends ICMP echo requests, collecting min/avg/max round-trip statistics. |
| `net ip [ipv4]` | Shows or overrides the local IPv4 address used for outbound ARP and IP headers. |
| `net dhcp` | Runs a DHCP discovery and installs the leased IPv4/netmask/gateway/DNS. |
| `net dns <host>` | Resolves a hostname to an IPv4 address (DNS cache). |
| `net http <url>` | HTTP/1.0 GET over TCP; prints status and body (HTTP cache on repeats). |
| `net cache [clear]` | Shows ARP/DNS/HTTP cache entry counts and paging pages in use, or clears the caches. |

### Example Session

1. `net list` — verify that `eth0` is present and note the MAC address logged during boot.
2. `net ip 10.0.2.15` — set a host address (required only if you want ARP replies to contain a non-zero sender IP).
3. `net arp 10.0.2.2` — warm the ARP cache for the virtual gateway; follow with `net poll watch` to process the reply.
4. `net ping 10.0.2.2 4` — send four echo requests; the shell reports packet loss plus RTT stats.

Because interrupts are not yet wired into the NIC, always run `net poll` (or use the `watch` loop) around traffic bursts to drain rings and service ARP/ICMP callbacks.

## Logging & Diagnostics

- The driver and protocol layers tag messages under the `net` module. Use `logs net` from the shell to dump `/System/Logs/net.log` after calling `klog_enable_proc_sink()` once per boot.
- `kdlg` continues to show the rolling klog buffer if you need a deeper dive into link state or transmit warnings (`tx ring full`, `frame rejected`, etc.).
- PCI probing also surfaces failures in `logs kernel` if the hardware is absent or lacks a usable BAR.

## Services & Background Work

- The `netd` service registers under `SYSTEM_SERVICE_NETD`. At boot it waits for `eth0`, runs DHCP, and logs the lease result, then sleeps.
- IPC rights are pre-provisioned so future user-space clients can exchange messages with the daemon once functionality lands.

## Limitations & Follow-Up Ideas

- e1000 is the only supported NIC, and the stack assumes a single interface slot.
- IPv4 fragmentation, TCP listeners/server sockets, multiple simultaneous TCP connections, and TLS (`https://`) are not implemented. TCP is a single polled client connection with in-order delivery. The browser supports `http://` only and shows an HTTPS message when a site requires TLS.
- ARP cache entries expire after 120 s and are refreshed opportunistically; use `net arp` to force resolution manually.
- `net poll` is required after every burst because interrupts are masked. Hooking ISR 11 to wake the scheduler would eliminate the busy-looping.
- The raw socket layer still exposes frames only; Ring 3 apps use `SYS_PMD_NET_HTTP` and `SYS_PMD_NET_INFO` instead of raw sockets.

Collectively, these pieces introduce a functioning Ethernet + ICMP pipeline suitable for integration tests and further protocol work in upcoming milestones.
